// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: the log. Every line goes to logcat (tag TASM2VR) and to files/vr_log.txt in the app's external
// files folder (the launcher's "Share a report" sends it), the last run's kept as vr_log_prev.txt.
#pragma once

#include <cstdarg>

namespace tvr {

enum LogLevel { kDebug = 3, kInfo = 4, kWarn = 5, kError = 6 };

bool log_open(const char* folder);  // the external files folder; lines before this wait in memory. false: not opened
const char* log_folder();           // the folder the log went to (null: none)
void logf(int level, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void vlogf(int level, const char* fmt, va_list ap);
// A line at most `every` times (a per-site counter), for things that could repeat each frame.
#define TVR_LOG_LIMITED(n, level, ...)          \
    do {                                        \
        static int tvr_seen_ = 0;               \
        if (tvr_seen_ < (n)) {                  \
            tvr_seen_++;                        \
            ::tvr::logf(level, __VA_ARGS__);    \
        }                                       \
    } while (0)

#define LOGI(...) ::tvr::logf(::tvr::kInfo, __VA_ARGS__)
#define LOGW(...) ::tvr::logf(::tvr::kWarn, __VA_ARGS__)
#define LOGE(...) ::tvr::logf(::tvr::kError, __VA_ARGS__)

double now_seconds();  // monotonic

// 0.6.0: a line another library wrote to logcat (RedMemories' runtime and the game it runs: its "aot:" lines say whether
// the recompiled engine is on), copied into vr_log.txt as "rt <level> <tag>: <text>" (logcat already has it). Every
// line for the first 400, then at most 40 a minute (warnings and errors 80 more); what is left out is counted and
// said once a minute.
void log_foreign(int prio, const char* tag, const char* text);
long log_foreign_lines();    // kept so far
long log_foreign_dropped();  // left out so far

}  // namespace tvr
