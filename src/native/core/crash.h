// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: a native crash's record. RedMemories' runtime (dynarmic) handles memory faults itself: its handler
// is called first, as it always was, and what it does not handle (a real crash, ours or the game's) is written to
// vr_native_crash.txt beside the log (the signal, the fault, the registers, the call stack as module + offset, the
// game's own ARM32 registers when the crash is in its code, and where the port was), then handed to Android's own crash
// dump. The launcher puts the record in its crash report.
#pragma once

#include "core/got.h"

namespace tvr::crash {

// Before the runtime is opened: this record is put in line for the fatal signals (Android's own crash dump after it).
void install(const char* folder);
// After the runtime is opened: its imports of sigaction/signal pointed here, so its handler stays in front.
void interpose(const LoadedLib& runtime);
// After the runtime's load and at the first frame: a handler it set by other ways is put in front all the same.
void adopt();
// On the game's thread: an alternate signal stack (a stack overflow is recorded too). Logs the chain once.
void thread_init();

// Where the port is now (a string that lives for good), written into a record.
void set_phase(const char* where);
const char* phase();
void set_frame(long frame);

// 0.6.0: where the port was in the last crash record, if that record is this version's ("" if none): read once by
// install(), before anything can overwrite it. A feature that calls into the game from a hook names its call's phase
// (kPhaseAimCall, kPhaseSceneCall) and stays off while the last crash was in it, so one bad call costs one run, not
// every test after it.
const char* last_crash_phase();
bool last_crash_in(const char* tag);
// the phases of the port's calls into the game from inside a hook (their tags are what last_crash_in looks for)
inline constexpr const char* kPhaseAimCall =
    "a game call from a hook: the target setter 0x1f843c (aim by hand; off the next start if it crashes)";
inline constexpr const char* kPhaseSceneCall =
    "a game call from a hook: the camera build 0x7b7ae8 from the scene draw (culling from the eyes; off the next "
    "start if it crashes)";
inline constexpr const char* kPhaseSenseCall =
    "a game call from a hook: its slow motion 0x330f70 or a sound 0x4ddf00 (Spider-Sense, the webs' sounds; off the "
    "next start if it crashes)";
inline constexpr const char* kPhaseSwingCall =
    "a game call from a hook: the swing's update 0x2dae3c / 0x2cb8a4 or the world's ray (Physics swinging; off the next "
    "start if it crashes)";

// The phase for a scope.
struct Phase {
    const char* prev;
    explicit Phase(const char* where) : prev(phase()) { set_phase(where); }
    ~Phase() { set_phase(prev); }
    Phase(const Phase&) = delete;
    Phase& operator=(const Phase&) = delete;
};

}  // namespace tvr::crash
