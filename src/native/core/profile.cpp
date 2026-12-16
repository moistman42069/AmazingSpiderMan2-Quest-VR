// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/profile.h"

#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <link.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/log.h"

namespace tvr::profile {
namespace {

constexpr int kRate = 200;             // samples a second of the thread's own time
constexpr std::uint32_t kRing = 8192;  // 40 s of them
struct Sample {
    std::uintptr_t pc, lr;
};
Sample g_ring[kRing];
std::atomic<std::uint32_t> g_count{0};
std::atomic<int> g_tid{0};
timer_t g_timer;
bool g_running = false, g_failed = false, g_handler_set = false;

// On the sampled thread, between two of its instructions: two stores, nothing else.
void on_sample(int, siginfo_t*, void* uc) {
    const int saved = errno;
    if (static_cast<int>(syscall(SYS_gettid)) == g_tid.load(std::memory_order_relaxed) && uc != nullptr) {
#if defined(__aarch64__)
        const auto& m = static_cast<ucontext_t*>(uc)->uc_mcontext;
        const std::uint32_t i = g_count.fetch_add(1, std::memory_order_relaxed);
        g_ring[i % kRing] = Sample{static_cast<std::uintptr_t>(m.pc), static_cast<std::uintptr_t>(m.regs[30])};
#endif
    }
    errno = saved;
}

struct Module {
    std::uintptr_t lo = 0, hi = 0, base = 0;
    std::string name;
};

int on_module(dl_phdr_info* info, size_t, void* out) {
    auto& v = *static_cast<std::vector<Module>*>(out);
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const auto& p = info->dlpi_phdr[i];
        if (p.p_type != PT_LOAD || (p.p_flags & PF_X) == 0) continue;
        Module m;
        m.base = info->dlpi_addr;
        m.lo = info->dlpi_addr + p.p_vaddr;
        m.hi = m.lo + p.p_memsz;
        const char* n = info->dlpi_name != nullptr ? info->dlpi_name : "";
        const char* slash = std::strrchr(n, '/');
        m.name = slash != nullptr ? slash + 1 : n;
        v.push_back(std::move(m));
    }
    return 0;
}

}  // namespace

bool running() { return g_running; }

void start() {
    if (g_running || g_failed) return;
    if (!g_handler_set) {
        struct sigaction sa {};
        struct sigaction old {};
        sa.sa_sigaction = &on_sample;
        sigfillset(&sa.sa_mask);
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
        if (sigaction(SIGPROF, nullptr, &old) != 0 || (old.sa_flags & SA_SIGINFO) != 0 || old.sa_handler != SIG_DFL ||
            sigaction(SIGPROF, &sa, nullptr) != 0) {
            g_failed = true;  // someone else's signal: left alone
            LOGI("profile: the sampling signal is in use: no profile");
            return;
        }
        g_handler_set = true;
    }
    const int tid = static_cast<int>(syscall(SYS_gettid));
    g_tid.store(tid);
    g_count.store(0);
    sigevent ev{};
    ev.sigev_notify = SIGEV_THREAD_ID;
    ev.sigev_signo = SIGPROF;
    ev.sigev_notify_thread_id = tid;
    if (timer_create(CLOCK_THREAD_CPUTIME_ID, &ev, &g_timer) != 0) {
        g_failed = true;
        LOGI("profile: no timer on the thread's clock: no profile");
        return;
    }
    itimerspec t{};
    t.it_interval.tv_nsec = t.it_value.tv_nsec = 1000000000L / kRate;
    if (timer_settime(g_timer, 0, &t, nullptr) != 0) {
        timer_delete(g_timer);
        g_failed = true;
        LOGI("profile: the timer would not start: no profile");
        return;
    }
    g_running = true;
}

void stop() {
    if (!g_running) return;
    timer_delete(g_timer);
    g_running = false;
}

void report(int frames) {
    const std::uint32_t total = g_count.exchange(0);
    const std::uint32_t n = std::min(total, kRing);
    if (n < 50) return;
    std::vector<Module> mods;
    dl_iterate_phdr(&on_module, &mods);
    std::unordered_map<std::string, int> by_module;
    struct Place {
        int hits = 0;
        // 0.6.1: where it was called from (the link register: exact for a leaf such as a division or a tree step):
        // "offset" in the same library, "library+offset" in another
        std::unordered_map<std::string, int> from;
    };
    std::unordered_map<std::string, std::unordered_map<std::uintptr_t, Place>> places;
    const auto find = [&](std::uintptr_t a) -> const Module* {
        for (const Module& m : mods) {
            if (a >= m.lo && a < m.hi) return &m;
        }
        return nullptr;
    };
    for (std::uint32_t i = 0; i < n; i++) {
        const Sample& s = g_ring[i];
        const Module* m = find(s.pc);
        const std::string name = m != nullptr ? m->name : "jit";  // code no library holds: the JIT's
        by_module[name]++;
        const std::uintptr_t off = m != nullptr ? s.pc - m->base : 0;
        Place& p = places[name][off & ~std::uintptr_t{0x3F}];
        p.hits++;
        if (const Module* f = find(s.lr)) {
            char key[96];
            if (f == m) std::snprintf(key, sizeof key, "%zx", static_cast<size_t>(s.lr - f->base));
            else std::snprintf(key, sizeof key, "%s+%zx", f->name.c_str(), static_cast<size_t>(s.lr - f->base));
            p.from[key]++;
        }
    }
    std::vector<std::pair<int, std::string>> shares;
    for (const auto& [name, c] : by_module) shares.emplace_back(c, name);
    std::sort(shares.rbegin(), shares.rend());
    char line[1000];
    int at = std::snprintf(line, sizeof line, "profile: %u samples (%.1f ms of the thread a frame):", total,
                           frames > 0 ? static_cast<double>(total) * 1000.0 / kRate / frames : 0.0);
    for (size_t i = 0; i < shares.size() && i < 10 && at < 900; i++) {
        at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " %s %.0f%%", shares[i].second.c_str(),
                            100.0 * shares[i].first / n);
    }
    LOGI("%s", line);
    for (size_t k = 0; k < shares.size() && k < 5; k++) {
        const std::string& name = shares[k].second;
        if (name == "jit" || shares[k].first * 50 < static_cast<int>(n)) continue;
        std::vector<std::pair<int, std::uintptr_t>> top;
        for (const auto& [off, p] : places[name]) top.emplace_back(p.hits, off);
        std::sort(top.rbegin(), top.rend());
        at = std::snprintf(line, sizeof line, "profile: %s:", name.c_str());
        const size_t most = k == 0 ? 60 : 20;
        for (size_t i = 0; i < top.size() && i < most && at < 960; i++) {
            at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " %zx*%d",
                                static_cast<size_t>(top[i].second), top[i].first);
        }
        LOGI("%s", line);
        // the hottest library's ten hottest places: who called them (tools/prof_sym.py names both)
        if (k != 0) continue;
        for (size_t i = 0; i < top.size() && i < 10; i++) {
            const Place& p = places[name][top[i].second];
            if (p.from.empty()) continue;
            std::vector<std::pair<int, std::string>> by;
            for (const auto& [key, c] : p.from) by.emplace_back(c, key);
            std::sort(by.rbegin(), by.rend());
            at = std::snprintf(line, sizeof line, "profile: called %s %zx:", name.c_str(),
                               static_cast<size_t>(top[i].second));
            for (size_t j = 0; j < by.size() && j < 6 && at < 900; j++) {
                at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " %s*%d", by[j].second.c_str(),
                                    by[j].first);
            }
            LOGI("%s", line);
        }
    }
}

}  // namespace tvr::profile
