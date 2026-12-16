// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/log.h"

#include <android/log.h>

#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace tvr {
namespace {

std::mutex g_mutex;
FILE* g_file = nullptr;
std::string g_folder;
std::string g_pending;  // lines logged before the folder was known
long g_bytes = 0;
constexpr long kMaxBytes = 24L << 20;  // a run's log stops growing past this

void write_line(const char* line) {
    if (g_file != nullptr) {
        if (g_bytes < kMaxBytes) {
            const size_t n = std::strlen(line);
            std::fwrite(line, 1, n, g_file);
            std::fputc('\n', g_file);
            std::fflush(g_file);
            g_bytes += static_cast<long>(n) + 1;
        }
    } else if (g_pending.size() < (1u << 20)) {
        g_pending += line;
        g_pending += '\n';
    }
}

}  // namespace

double now_seconds() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
}

// the log's clock: seconds since its first line (the port's lines and the runtime's on one clock)
static double log_start() {
    static const double start = now_seconds();
    return start;
}

bool log_open(const char* folder) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_file != nullptr) {
        return true;
    }
    if (folder == nullptr || folder[0] == 0) {
        return false;
    }
    mkdir(folder, 0770);
    const std::string path = std::string(folder) + "/vr_log.txt";
    const std::string prev = std::string(folder) + "/vr_log_prev.txt";
    // 0.6.4 (the owner's frozen run: its log was gone, two quick launches after it): the three runs before are kept
    // (vr_log_prev.txt, vr_log_prev2.txt, vr_log_prev3.txt), not only one
    const std::string prev2 = std::string(folder) + "/vr_log_prev2.txt";
    const std::string prev3 = std::string(folder) + "/vr_log_prev3.txt";
    std::rename(prev2.c_str(), prev3.c_str());
    std::rename(prev.c_str(), prev2.c_str());
    std::rename(path.c_str(), prev.c_str());
    g_file = std::fopen(path.c_str(), "w");
    if (g_file == nullptr) {
        __android_log_print(ANDROID_LOG_WARN, "TASM2VR", "could not open %s", path.c_str());
        return false;
    }
    time_t t = time(nullptr);
    char stamp[64];
    strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", localtime(&t));
    std::fprintf(g_file, "TASM2 Quest VR log, %s\n", stamp);
    if (!g_pending.empty()) {
        std::fwrite(g_pending.data(), 1, g_pending.size(), g_file);
        g_pending.clear();
    }
    std::fflush(g_file);
    g_folder = folder;
    return true;
}

const char* log_folder() { return g_folder.empty() ? nullptr : g_folder.c_str(); }

namespace {
long g_foreign_kept = 0, g_foreign_dropped = 0, g_foreign_dropped_told = 0;
double g_foreign_window = -1;
int g_foreign_in_window = 0, g_foreign_warn_in_window = 0;
}  // namespace

void log_foreign(int prio, const char* tag, const char* text) {
    const double start = log_start();
    const double now = now_seconds();
    static const char kLevel[] = "??VDIWEF";
    char line[1100];
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_foreign_window < 0 || now - g_foreign_window >= 60.0) {
        if (g_foreign_dropped > g_foreign_dropped_told) {
            snprintf(line, sizeof line, "%9.3f I rt: %ld of the runtime's lines left out of this file in the last minute "
                     "(logcat has them; %ld kept so far)", now - start, g_foreign_dropped - g_foreign_dropped_told,
                     g_foreign_kept);
            write_line(line);
            g_foreign_dropped_told = g_foreign_dropped;
        }
        g_foreign_window = now;
        g_foreign_in_window = g_foreign_warn_in_window = 0;
    }
    const bool serious = prio >= kWarn;
    bool keep = g_foreign_kept < 400;
    if (!keep && g_foreign_in_window < 40) {
        keep = true;
        g_foreign_in_window++;
    } else if (!keep && serious && g_foreign_warn_in_window < 80) {
        keep = true;
        g_foreign_warn_in_window++;
    }
    if (!keep) {
        g_foreign_dropped++;
        return;
    }
    g_foreign_kept++;
    snprintf(line, sizeof line, "%9.3f %c rt %s: %s", now - start, kLevel[prio & 7], tag != nullptr ? tag : "?",
             text != nullptr ? text : "");
    // one line per line: the runtime's own newlines kept inside it
    for (char* c = line; *c != 0; c++) {
        if (*c == '\n' || *c == '\r') *c = ' ';
    }
    write_line(line);
}

long log_foreign_lines() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_foreign_kept;
}

long log_foreign_dropped() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_foreign_dropped;
}

void vlogf(int level, const char* fmt, va_list ap) {
    char body[1024];
    vsnprintf(body, sizeof body, fmt, ap);
    __android_log_write(level, "TASM2VR", body);
    const double start = log_start();
    char line[1100];
    const char* tag = level >= kError ? "E" : level >= kWarn ? "W" : level >= kInfo ? "I" : "D";
    snprintf(line, sizeof line, "%9.3f %s %s", now_seconds() - start, tag, body);
    std::lock_guard<std::mutex> lock(g_mutex);
    write_line(line);
}

void logf(int level, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlogf(level, fmt, ap);
    va_end(ap);
}

}  // namespace tvr
