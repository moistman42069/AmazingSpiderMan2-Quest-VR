// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: hooks in the game's own (ARM32) code, through RedMemories' runtime. The runtime installs its hooks
// in game_hooks::install, called from its JNI_OnLoad; that call is pointed at ours (an import slot), which installs
// the port's after the runtime's own.
#pragma once

#include <cstdint>

#include "core/host.h"

namespace tvr::guest {

// A hook at a guest address, run before the instruction there (the runtime's hooks::install_at). `fn` returns true
// to return from the hooked function at once (r0 as it set), false to run it.
// The runtime MOVES the two instructions at the address (address and address + 4) into a trampoline and writes its
// jump over them; it aborts the whole game when one of them uses the PC in a way it cannot move (0.3.0's crash at
// Play: a `blx r2`). Both words are checked here before the hook goes in (runtime_can_move), and by
// tools/hook_check.py at build time against the game's binary.
struct HookSpec {
    std::uint32_t address;
    const char* name;
    GuestHook fn;
    std::uint32_t expect;   // the guest instruction word expected at address (0: not checked)
    std::uint32_t expect2;  // ... and at address + 4 (0: not checked)
};

// Whether RedMemories' hooks::install_at can move this ARM instruction into its trampoline (its install_fn's rule:
// a literal load from pc, `add rX, pc, rY` and an unconditional `b` are rewritten; any other branch, or a pc in the
// Rn, Rd or Rm field, is fatal).
bool runtime_can_move(std::uint32_t word);

// Before the runtime's JNI_OnLoad.
bool interpose(const LoadedLib& runtime);

// After the runtime's JNI_OnLoad: whether the port's hooks went in.
int installed_count();
// 0.6.0, for the log: every installed hook with how many times it ran so far ("name 0x... N"), and how many never ran.
int report_runs(const char* when);

// Reads a guest word (0 when guest memory is not mapped yet).
std::uint32_t read_u32(std::uint32_t address);
float read_f32(std::uint32_t address);
void write_f32(std::uint32_t address, float value);

}  // namespace tvr::guest
