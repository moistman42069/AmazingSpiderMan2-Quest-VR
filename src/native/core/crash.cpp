// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: a native crash's record (crash.h says how). Everything in the signal handler is done with system
// calls and fixed buffers: no allocation, no locks.
#include "core/crash.h"

#include <android/log.h>
#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <ucontext.h>
#include <unistd.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "core/host.h"
#include "core/log.h"

#ifndef TASM2VR_VERSION
#define TASM2VR_VERSION "dev"
#endif

namespace tvr::crash {
namespace {

constexpr int kSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP};
constexpr int kNum = static_cast<int>(sizeof kSignals / sizeof kSignals[0]);

struct Slot {
    struct sigaction original {};  // what was there before this record (Android's crash dump)
    struct sigaction inner {};     // the runtime's, called first
    std::atomic<bool> has_inner{false};
};
Slot g_slot[kNum];
std::atomic<bool> g_installed{false};

// Per thread while the runtime's handler runs for it (a fault is per thread; several may fault at once).
struct Running {
    std::atomic<int> tid{0};
    uintptr_t sp = 0;
    int sig = 0;
    siginfo_t info{};
    void* uc = nullptr;
    std::atomic<int> gave_up{0};
};
Running g_running[64];

char g_path[600];
char g_log[600];
char g_build_id[48] = "?";
std::atomic<const char*> g_phase{"starting"};
std::atomic<long> g_frame{-1};
timespec g_start{};
std::atomic<int> g_recorded{0};

// The runtime's last log lines, copied as they pass through its __android_log_write import: its fatal() logs why
// (tag "ASM") just before it aborts, and that line goes into the record.
constexpr int kLines = 24;
constexpr int kLineLen = 360;
char g_lines[kLines][kLineLen];
std::atomic<unsigned> g_line_next{0};
int (*g_real_log_write)(int, const char*, const char*) = nullptr;

int their_log_write(int prio, const char* tag, const char* text) {
    const unsigned k = g_line_next.fetch_add(1, std::memory_order_relaxed) % kLines;
    static const char kLevel[] = "??VDIWEF";
    snprintf(g_lines[k], kLineLen, "%c %s: %s", kLevel[prio & 7], tag != nullptr ? tag : "?",
             text != nullptr ? text : "");
    // 0.6.0: into vr_log.txt too (the AOT's "aot:" line, the game's own lines), within log_foreign's budget
    if (g_recorded.load(std::memory_order_relaxed) == 0) log_foreign(prio, tag, text);
    return g_real_log_write != nullptr ? g_real_log_write(prio, tag, text) : __android_log_write(prio, tag, text);
}

// Asking the runtime for this thread's guest CPU from inside a record: Cpu::current() aborts when there is none
// (0.3.0's record ended there). Cpu::has_current() is asked first; a fault or abort all the same jumps back here.
sigjmp_buf g_probe_jmp;
std::atomic<int> g_probe_tid{0};

int index_of(int sig) {
    for (int i = 0; i < kNum; i++) {
        if (kSignals[i] == sig) return i;
    }
    return -1;
}

pid_t tid_now() { return static_cast<pid_t>(syscall(SYS_gettid)); }

Running* running_for(pid_t tid) {
    for (Running& r : g_running) {
        if (r.tid.load(std::memory_order_acquire) == tid) return &r;
    }
    return nullptr;
}

Running* take_running(pid_t tid) {
    for (Running& r : g_running) {
        int free = 0;
        if (r.tid.compare_exchange_strong(free, tid)) return &r;
    }
    return nullptr;
}

const char* signal_name(int sig) {
    switch (sig) {
        case SIGSEGV: return "SIGSEGV (a bad memory access)";
        case SIGBUS: return "SIGBUS (a bad memory access)";
        case SIGILL: return "SIGILL (an illegal instruction)";
        case SIGFPE: return "SIGFPE (an arithmetic fault)";
        case SIGABRT: return "SIGABRT (abort)";
        case SIGTRAP: return "SIGTRAP (a trap)";
        default: return "?";
    }
}

// ---- writing, signal-safe

void out(int fd, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void out(int fd, const char* fmt, ...) {
    if (fd < 0) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0) {
        const ssize_t w = write(fd, buf, static_cast<size_t>(n < static_cast<int>(sizeof buf) ? n : sizeof buf - 1));
        (void)w;
    }
}

bool read_mem(uintptr_t at, void* to, size_t n) {
    iovec local{to, n};
    iovec remote{reinterpret_cast<void*>(at), n};
    return syscall(SYS_process_vm_readv, getpid(), &local, 1, &remote, 1, 0) == static_cast<long>(n);
}

// ---- addresses to modules (one pass over /proc/self/maps)

constexpr int kAddrs = 96;
struct Where {
    uintptr_t addr = 0;
    char module[96] = "";
    uintptr_t offset = 0;
    bool found = false;
    bool exec = false;
};
Where g_where[kAddrs];
int g_where_n = 0;

void want(uintptr_t a) {
    if (a == 0 || g_where_n >= kAddrs) return;
    for (int i = 0; i < g_where_n; i++) {
        if (g_where[i].addr == a) return;
    }
    g_where[g_where_n++] = Where{a};
}

uintptr_t hex(const char*& p) {
    uintptr_t v = 0;
    for (;; p++) {
        const char c = *p;
        if (c >= '0' && c <= '9') v = v * 16 + static_cast<uintptr_t>(c - '0');
        else if (c >= 'a' && c <= 'f') v = v * 16 + static_cast<uintptr_t>(c - 'a' + 10);
        else break;
    }
    return v;
}

void maps_line(const char* line) {
    // start-end perms offset dev inode path
    const char* p = line;
    const uintptr_t lo = hex(p);
    if (*p != '-') return;
    p++;
    const uintptr_t hi = hex(p);
    if (*p != ' ') return;
    p++;
    const bool x = p[2] == 'x';
    p += 5;
    const uintptr_t off = hex(p);
    // the path: after the inode, past the spaces
    int fields = 0;
    while (*p != 0 && fields < 2) {
        while (*p == ' ') p++;
        while (*p != ' ' && *p != 0) p++;
        fields++;
    }
    while (*p == ' ') p++;
    for (int i = 0; i < g_where_n; i++) {
        Where& w = g_where[i];
        if (w.found || w.addr < lo || w.addr >= hi) continue;
        w.found = true;
        w.exec = x;
        w.offset = w.addr - lo + off;
        const char* name = *p != 0 ? p : "anonymous memory";
        const char* slash = std::strrchr(name, '/');
        if (slash != nullptr && name[0] == '/') name = slash + 1;
        std::strncpy(w.module, name, sizeof w.module - 1);
        w.module[sizeof w.module - 1] = 0;
    }
}

void resolve() {
    const int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    char chunk[4096];
    char line[512];
    size_t len = 0;
    for (;;) {
        const ssize_t n = read(fd, chunk, sizeof chunk);
        if (n <= 0) break;
        for (ssize_t i = 0; i < n; i++) {
            if (chunk[i] == '\n') {
                line[len] = 0;
                maps_line(line);
                len = 0;
            } else if (len + 1 < sizeof line) {
                line[len++] = chunk[i];
            }
        }
    }
    close(fd);
}

const Where* where_of(uintptr_t a) {
    for (int i = 0; i < g_where_n; i++) {
        if (g_where[i].addr == a) return &g_where[i];
    }
    return nullptr;
}

void describe(int fd, const char* label, uintptr_t a) {
    const Where* w = where_of(a);
    if (w == nullptr || !w->found) {
        out(fd, "  %-6s %016lx  (not mapped)\n", label, static_cast<unsigned long>(a));
    } else {
        out(fd, "  %-6s %016lx  %s + 0x%lx%s\n", label, static_cast<unsigned long>(a), w->module,
            static_cast<unsigned long>(w->offset), w->exec ? "" : " (not code)");
    }
}

// ---- the call stack by frame records (x29 chain); the kernel links a signal frame's record to the interrupted one

constexpr int kFrames = 48;

int walk(uintptr_t fp, uintptr_t sp, uintptr_t* pcs, int max) {
    int n = 0;
    uintptr_t prev = sp;
    for (int i = 0; i < 256 && n < max; i++) {
        if (fp == 0 || (fp & 7) != 0 || fp < prev || fp - prev > (32u << 20)) break;
        uintptr_t rec[2];
        if (!read_mem(fp, rec, sizeof rec)) break;
        const uintptr_t lr = rec[1] & 0x0000FFFFFFFFFFFFull;  // without a pointer tag
        if (lr == 0) break;
        pcs[n++] = lr;
        prev = fp;
        fp = rec[0];
    }
    return n;
}

#if defined(__aarch64__)
struct Regs {
    uintptr_t x[31];
    uintptr_t sp, pc;
    uintptr_t fault;
    bool valid;
};
Regs regs_of(void* ucv) {
    Regs r{};
    if (ucv == nullptr) return r;
    const auto* uc = static_cast<const ucontext_t*>(ucv);
    for (int i = 0; i < 31; i++) r.x[i] = uc->uc_mcontext.regs[i];
    r.sp = uc->uc_mcontext.sp;
    r.pc = uc->uc_mcontext.pc;
    r.fault = uc->uc_mcontext.fault_address;
    r.valid = true;
    return r;
}
#else
struct Regs {
    uintptr_t x[31];
    uintptr_t sp, pc, fault;
    bool valid;
};
Regs regs_of(void*) { return Regs{}; }
#endif

void context(int fd, const char* title, int sig, const siginfo_t* info, void* uc) {
    const Regs r = regs_of(uc);
    out(fd, "\n%s: %s, code %d, fault address %p\n", title, signal_name(sig), info != nullptr ? info->si_code : 0,
        info != nullptr ? info->si_addr : nullptr);
    if (!r.valid) return;
    uintptr_t pcs[kFrames];
    const int n = walk(r.x[29], r.sp, pcs, kFrames);
    g_where_n = 0;
    want(r.pc);
    want(r.x[30]);
    for (int i = 0; i < n; i++) want(pcs[i]);
    resolve();
    describe(fd, "pc", r.pc);
    describe(fd, "lr", r.x[30]);
    out(fd, "  sp     %016lx\n", static_cast<unsigned long>(r.sp));
    out(fd, "call stack (return addresses):\n");
    for (int i = 0; i < n; i++) {
        char label[8];
        snprintf(label, sizeof label, "#%02d", i);
        describe(fd, label, pcs[i]);
    }
    out(fd, "registers:\n");
    for (int i = 0; i < 31; i += 4) {
        char line[256];
        int used = 0;
        for (int k = i; k < i + 4 && k < 31; k++) {
            used += snprintf(line + used, sizeof line - static_cast<size_t>(used), "  x%-2d %016lx", k,
                             static_cast<unsigned long>(r.x[k]));
        }
        out(fd, "%s\n", line);
    }
}

void record(int sig, const siginfo_t* info, void* uc, const char* how) {
    const int fd = open(g_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    const long ms = (now.tv_sec - g_start.tv_sec) * 1000L + (now.tv_nsec - g_start.tv_nsec) / 1000000L;
    char thread[20] = "?";
    prctl(PR_GET_NAME, thread, 0, 0, 0);
    const pid_t tid = tid_now();
    const char* where = g_phase.load();
    out(fd, "TASM2 Quest VR: native crash record\n");
    out(fd, "TASM2 Quest VR %s, libtasm2.so build %s\n", TASM2VR_VERSION, g_build_id);
    out(fd, "time since the library loaded: %ld.%03ld s; the port's frame %ld\n", ms / 1000, ms % 1000,
        g_frame.load());
    out(fd, "thread %d (%s)%s\n", tid, thread, tid == getpid() ? " (the main thread)" : "");
    out(fd, "the port was: %s\n", where != nullptr ? where : "?");
    out(fd, "how it came here: %s\n", how);
    context(fd, "the fault", sig, info, uc);
    // an abort inside the runtime's handling of a fault on this thread: that fault too
    if (sig == SIGABRT || sig == SIGTRAP) {
        for (Running& r : g_running) {
            if (r.tid.load() == tid && r.uc != nullptr) {
                context(fd, "the fault the runtime was handling", r.sig, &r.info, r.uc);
                break;
            }
        }
    }
    // what the runtime logged last (its fatal() says why it aborts, in Italian: "hooks: ... usa il PC" and the like)
    const unsigned next = g_line_next.load();
    bool any = false;
    for (unsigned k = next > static_cast<unsigned>(kLines) ? next - kLines : 0; k < next; k++) {
        const char* text = g_lines[k % kLines];
        if (text[0] == 0) continue;
        if (!any) out(fd, "\nthe game's runtime logged last (newest last):\n");
        any = true;
        out(fd, "  %s\n", text);
    }
    // one line in the log, and logcat (before the guest CPU is asked for: nothing can cut it off)
    const Regs r = regs_of(uc);
    char line[700];
    const int n = snprintf(line, sizeof line,
                           "%5ld.%03ld E crash: %s at pc %016lx (the port was: %s); vr_native_crash.txt has the record\n",
                           ms / 1000, ms % 1000, signal_name(sig), static_cast<unsigned long>(r.pc),
                           where != nullptr ? where : "?");
    const int lfd = open(g_log, O_WRONLY | O_APPEND | O_CLOEXEC);
    if (lfd >= 0) {
        const ssize_t w = write(lfd, line, static_cast<size_t>(n > 0 ? n : 0));
        (void)w;
        close(lfd);
    }
    __android_log_write(ANDROID_LOG_FATAL, "TASM2VR", line);
    // the game's own ARM32 registers when this thread is running its code (last: the runtime is asked)
    if (g_host.cpu_current != nullptr && g_host.cpu_has_current != nullptr && g_host.jit_regs != nullptr) {
        g_probe_tid.store(tid);
        if (sigsetjmp(g_probe_jmp, 1) == 0) {
            Cpu* cpu = g_host.cpu_has_current() ? g_host.cpu_current() : nullptr;
            const uint32_t* gr = cpu != nullptr ? guest_regs(*cpu) : nullptr;
            if (gr != nullptr) {
                out(fd, "\nthe game's ARM32 registers (this thread's guest CPU; the game's binary libtasm2arm32.so):\n");
                for (int i = 0; i < 16; i += 4) {
                    out(fd, "  r%-2d %08x  r%-2d %08x  r%-2d %08x  r%-2d %08x\n", i, gr[i], i + 1, gr[i + 1], i + 2,
                        gr[i + 2], i + 3, gr[i + 3]);
                }
            } else {
                out(fd, "\n(this thread runs no guest CPU: no ARM32 registers of the game)\n");
            }
        } else {
            out(fd, "\n(the guest CPU could not be read on this thread)\n");
        }
        g_probe_tid.store(0);
    }
    if (fd >= 0) close(fd);
}

void handler(int sig, siginfo_t* info, void* uc);

struct sigaction ours(int i) {
    struct sigaction sa {};
    sa.sa_sigaction = &handler;
    sigfillset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    if (g_slot[i].has_inner.load()) {
        // as the runtime asked for its handler (SA_NODEFER above all: a fault inside its handler must reach it)
        sa.sa_mask = g_slot[i].inner.sa_mask;
        sa.sa_flags = (g_slot[i].inner.sa_flags & ~SA_RESETHAND) | SA_SIGINFO;
    }
    return sa;
}

void reinstall(int i) {
    const struct sigaction sa = ours(i);
    sigaction(kSignals[i], &sa, nullptr);
}

// The fault is fatal: the record, then Android's crash dump (or the default: the process ends).
void fatal(int i, int sig, siginfo_t* info, void* uc, const char* how) {
    if (g_recorded.exchange(1) == 0) record(sig, info, uc, how);
    Slot& s = g_slot[i];
    sigaction(sig, &s.original, nullptr);
    if ((s.original.sa_flags & SA_SIGINFO) != 0 && s.original.sa_sigaction != nullptr) {
        s.original.sa_sigaction(sig, info, uc);
        return;
    }
    if (s.original.sa_handler == SIG_IGN || s.original.sa_handler == SIG_DFL) {
        struct sigaction dfl {};
        dfl.sa_handler = SIG_DFL;
        sigaction(sig, &dfl, nullptr);
        // a fault comes back as the instruction runs again; one sent (abort, kill) is sent again
        if (info == nullptr || info->si_code <= 0 || sig == SIGABRT) raise(sig);
        return;
    }
    s.original.sa_handler(sig);
}

void handler(int sig, siginfo_t* info, void* uc) {
    const int i = index_of(sig);
    if (i < 0) return;
    Slot& s = g_slot[i];
    const pid_t tid = tid_now();
    if (g_probe_tid.load() == tid) {
        siglongjmp(g_probe_jmp, 1);  // the guest CPU probe of a record failed: the record goes on without it
    }
    char marker = 0;
    const auto here = reinterpret_cast<uintptr_t>(&marker);
    Running* mine = running_for(tid);
    if (mine != nullptr && mine->sig == sig && mine->sp > here && mine->sp - here < (1u << 20)) {
        // called back from inside the runtime's handler (it passes on what it cannot handle): a real crash
        fatal(i, sig, &mine->info, mine->uc, "the game's runtime could not handle it and passed it on");
        return;
    }
    if (mine != nullptr && mine->sig == sig) mine->tid.store(0);  // left over (a handler that jumped out of it)
    if (!s.has_inner.load()) {
        fatal(i, sig, info, uc, "no handler in front of this record");
        return;
    }
    Running* r = take_running(tid);
    if (r != nullptr) {
        r->sp = here;
        r->sig = sig;
        r->info = *info;
        r->uc = uc;
        r->gave_up.store(0);
    }
    const struct sigaction inner = s.inner;
    if ((inner.sa_flags & SA_SIGINFO) != 0) {
        inner.sa_sigaction(sig, info, uc);
    } else if (inner.sa_handler != SIG_DFL && inner.sa_handler != SIG_IGN) {
        inner.sa_handler(sig);
    }
    bool gave_up = r != nullptr && r->gave_up.load() != 0;
    if (r != nullptr) {
        r->uc = nullptr;
        r->tid.store(0);
    }
    // what is installed now: the runtime may have set the default itself (giving up) or a new handler, not through its
    // imports
    struct sigaction now {};
    if (sigaction(sig, nullptr, &now) == 0) {
        const bool siginfo = (now.sa_flags & SA_SIGINFO) != 0;
        if (!siginfo && (now.sa_handler == SIG_DFL || now.sa_handler == SIG_IGN)) {
            gave_up = true;
            reinstall(i);
        } else if (siginfo ? now.sa_sigaction != &handler : true) {
            s.inner = now;  // its new handler, in front from now on
            s.has_inner.store(true);
            reinstall(i);
        }
    }
    if (gave_up) fatal(i, sig, info, uc, "the game's runtime gave it up (set the default handler)");
}

// ---- the runtime's own sigaction and signal, pointed here

int (*g_real_sigaction)(int, const struct sigaction*, struct sigaction*) = nullptr;

int their_sigaction(int sig, const struct sigaction* act, struct sigaction* old) {
    const int i = index_of(sig);
    if (i < 0 || !g_installed.load()) return sigaction(sig, act, old);
    Slot& s = g_slot[i];
    if (old != nullptr) *old = s.has_inner.load() ? s.inner : ours(i);
    if (act != nullptr) {
        const bool off = (act->sa_flags & SA_SIGINFO) == 0 && (act->sa_handler == SIG_DFL || act->sa_handler == SIG_IGN);
        if (off) {
            if (Running* r = running_for(tid_now())) r->gave_up.store(1);
        } else {
            s.inner = *act;
            s.has_inner.store(true);
        }
        reinstall(i);
    }
    return 0;
}

int their_sigaction64(int sig, const struct sigaction64* act, struct sigaction64* old) {
    static_assert(sizeof(struct sigaction64) == sizeof(struct sigaction), "LP64: one layout");
    return their_sigaction(sig, reinterpret_cast<const struct sigaction*>(act), reinterpret_cast<struct sigaction*>(old));
}

sighandler_t their_signal(int sig, sighandler_t fn) {
    if (index_of(sig) < 0 || !g_installed.load()) return signal(sig, fn);
    struct sigaction act {}, old{};
    act.sa_handler = fn;
    act.sa_flags = SA_RESTART;
    their_sigaction(sig, &act, &old);
    return (old.sa_flags & SA_SIGINFO) != 0 ? reinterpret_cast<sighandler_t>(old.sa_sigaction) : old.sa_handler;
}

void read_build_id() {
    Dl_info info{};
    if (dladdr(reinterpret_cast<void*>(&read_build_id), &info) == 0) return;
    struct Ctx {
        uintptr_t base;
        char* out;
    } ctx{reinterpret_cast<uintptr_t>(info.dli_fbase), g_build_id};
    dl_iterate_phdr(
        [](dl_phdr_info* pi, size_t, void* data) -> int {
            auto* c = static_cast<Ctx*>(data);
            if (pi->dlpi_addr != c->base) return 0;
            for (int i = 0; i < pi->dlpi_phnum; i++) {
                const ElfW(Phdr)& ph = pi->dlpi_phdr[i];
                if (ph.p_type != PT_NOTE) continue;
                const auto* p = reinterpret_cast<const uint8_t*>(pi->dlpi_addr + ph.p_vaddr);
                const uint8_t* end = p + ph.p_memsz;
                while (p + 12 <= end) {
                    uint32_t namesz, descsz, type;
                    std::memcpy(&namesz, p, 4);
                    std::memcpy(&descsz, p + 4, 4);
                    std::memcpy(&type, p + 8, 4);
                    const uint8_t* name = p + 12;
                    const uint8_t* desc = name + ((namesz + 3) & ~3u);
                    if (type == NT_GNU_BUILD_ID && namesz == 4 && std::memcmp(name, "GNU", 4) == 0) {
                        int k = 0;
                        for (uint32_t b = 0; b < descsz && k + 2 < 47; b++) k += snprintf(c->out + k, 3, "%02x", desc[b]);
                        return 1;
                    }
                    p = desc + ((descsz + 3) & ~3u);
                }
            }
            return 1;
        },
        &ctx);
}

}  // namespace

static char g_last_phase[512] = "";

// The record a crash of the last run left (this version's only): where the port was.
static void read_last_record() {
    FILE* f = std::fopen(g_path, "r");
    if (f == nullptr) return;
    char line[600];
    bool ours = false;
    char want[96];
    snprintf(want, sizeof want, "TASM2 Quest VR %s,", TASM2VR_VERSION);
    for (int n = 0; n < 12 && std::fgets(line, sizeof line, f) != nullptr; n++) {
        if (std::strncmp(line, want, std::strlen(want)) == 0) ours = true;
        static const char kWas[] = "the port was: ";
        if (ours && std::strncmp(line, kWas, sizeof kWas - 1) == 0) {
            snprintf(g_last_phase, sizeof g_last_phase, "%s", line + sizeof kWas - 1);
            const size_t l = std::strlen(g_last_phase);
            if (l > 0 && g_last_phase[l - 1] == '\n') g_last_phase[l - 1] = 0;
            break;
        }
    }
    std::fclose(f);
}

const char* last_crash_phase() { return g_last_phase; }
bool last_crash_in(const char* tag) { return tag != nullptr && tag[0] != 0 && std::strstr(g_last_phase, tag) != nullptr; }

void install(const char* folder) {
    if (g_installed.load()) return;
    clock_gettime(CLOCK_MONOTONIC, &g_start);
    snprintf(g_path, sizeof g_path, "%s/vr_native_crash.txt", folder != nullptr ? folder : ".");
    read_last_record();
    if (g_last_phase[0] != 0) LOGW("crash: this version's last run crashed where the port was: %s", g_last_phase);
    snprintf(g_log, sizeof g_log, "%s/vr_log.txt", folder != nullptr ? folder : ".");
    read_build_id();
    for (int i = 0; i < kNum; i++) {
        sigaction(kSignals[i], nullptr, &g_slot[i].original);
        reinstall(i);
    }
    g_installed.store(true);
    LOGI("crash: a native crash is recorded in vr_native_crash.txt (libtasm2.so build %s)", g_build_id);
}

void interpose(const LoadedLib& runtime) {
    if (!g_installed.load()) return;
    int n = 0;
    n += patch_import(runtime, "sigaction", reinterpret_cast<void*>(&their_sigaction), nullptr);
    n += patch_import(runtime, "sigaction64", reinterpret_cast<void*>(&their_sigaction64), nullptr);
    n += patch_import(runtime, "signal", reinterpret_cast<void*>(&their_signal), nullptr);
    n += patch_import(runtime, "bsd_signal", reinterpret_cast<void*>(&their_signal), nullptr);
    LOGI("crash: %d of the runtime's signal imports go through the record", n);
    void* real = nullptr;
    if (patch_import(runtime, "__android_log_write", reinterpret_cast<void*>(&their_log_write), &real) > 0 &&
        real != nullptr) {
        g_real_log_write = reinterpret_cast<int (*)(int, const char*, const char*)>(real);
        LOGI("crash: the runtime's log lines are kept for the record, and copied into this log (\"rt\" lines: its "
             "\"aot:\" lines say whether the recompiled engine is on)");
    }
}

void adopt() {
    if (!g_installed.load()) return;
    for (int i = 0; i < kNum; i++) {
        struct sigaction now {};
        if (sigaction(kSignals[i], nullptr, &now) != 0) continue;
        const bool ours_now = (now.sa_flags & SA_SIGINFO) != 0 && now.sa_sigaction == &handler;
        const bool off = (now.sa_flags & SA_SIGINFO) == 0 && (now.sa_handler == SIG_DFL || now.sa_handler == SIG_IGN);
        if (ours_now) continue;
        if (!off) {
            // a handler set in front (the runtime's, from its constructors or a raw system call): called first
            g_slot[i].inner = now;
            g_slot[i].has_inner.store(true);
            Dl_info info{};
            const void* fn = (now.sa_flags & SA_SIGINFO) != 0 ? reinterpret_cast<const void*>(now.sa_sigaction)
                                                               : reinterpret_cast<const void*>(now.sa_handler);
            const bool named = dladdr(fn, &info) != 0 && info.dli_fname != nullptr;
            LOGI("crash: signal %d: the handler in %s (+0x%lx) is called first, this record after it", kSignals[i],
                 named ? info.dli_fname : "?",
                 named ? static_cast<unsigned long>(reinterpret_cast<uintptr_t>(fn) -
                                                    reinterpret_cast<uintptr_t>(info.dli_fbase))
                       : 0UL);
        }
        reinstall(i);
    }
}

void thread_init() {
    static std::atomic<pid_t> done{0};
    const pid_t tid = tid_now();
    if (done.exchange(tid) == tid) return;
    stack_t old{};
    if (sigaltstack(nullptr, &old) == 0 && (old.ss_flags & SS_DISABLE) != 0) {
        constexpr size_t kSize = 128 * 1024;
        void* mem = mmap(nullptr, kSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mem != MAP_FAILED) {
            stack_t st{};
            st.ss_sp = mem;
            st.ss_size = kSize;
            if (sigaltstack(&st, nullptr) != 0) munmap(mem, kSize);
        }
    }
    adopt();
}

void set_phase(const char* where) { g_phase.store(where, std::memory_order_relaxed); }
const char* phase() { return g_phase.load(std::memory_order_relaxed); }
void set_frame(long frame) { g_frame.store(frame, std::memory_order_relaxed); }

}  // namespace tvr::crash
