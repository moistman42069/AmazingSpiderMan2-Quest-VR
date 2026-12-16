// SPDX-License-Identifier: GPL-3.0-or-later
// RedMemories' runtime (shipped as libtasmr.so): it loads and runs the game's original ARM32 code (dynarmic + the
// recompiled libtasm2aot.so). Our libtasm2.so stands in front of it: this file opens it and reaches the parts we use.
#pragma once

#include <jni.h>

#include <cstdint>

#include "core/got.h"

namespace tvr {

struct Cpu;  // the runtime's guest CPU (opaque)

using GuestHook = bool (*)(Cpu&);  // true: the hooked guest function returns at once (r0 as set); false: it runs

struct NativeMethod {  // a row of the runtime's kNativeMethods (48 bytes)
    const char* class_name;
    const char* name;
    const char* signature;
    void* fn;
    const char* guest_symbol;
    void* slot;
};

struct Host {
    void* handle = nullptr;
    LoadedLib lib;
    jint (*jni_onload)(JavaVM*, void*) = nullptr;
    NativeMethod* natives = nullptr;
    long native_count = 0;
    // internals (checked: null when the bytes there are not the ones expected)
    uint8_t** mem_base = nullptr;                                     // mem::g_base: guest address 0 in our memory
    void (*install_at)(uint32_t, const char*, GuestHook) = nullptr;   // hooks::install_at
    uint32_t* (*jit_regs)(void* jit) = nullptr;                       // Dynarmic::A32::Jit::Regs(): r0..r15
    uint32_t* (*jit_ext_regs)(void* jit) = nullptr;                   // ExtRegs(): s0..s63
    uint32_t (*cpu_call)(uint32_t, const uint32_t*, unsigned long) = nullptr;  // Cpu::call (static: w0 the guest address, x1 the args, x2 their count: runtime 0xafe14..0xafe28)
    Cpu* (*cpu_current)() = nullptr;                                   // aborts the game when there is none
    bool (*cpu_has_current)() = nullptr;                               // Cpu::has_current (never aborts)
    void* game_hooks_install = nullptr;                                // game_hooks::install (exported)
};

extern Host g_host;

bool host_open(const char* library, char* why, int why_size);

// The runtime's own native for a Java method (null: none).
void* host_native(const char* class_name, const char* name);

// The guest's registers inside a hook.
uint32_t* guest_regs(Cpu& cpu);
float* guest_sregs(Cpu& cpu);  // s0..s63 (VFP), as floats

// Where the runtime puts the game's code in guest memory: its file addresses plus 16 MB (hooks::install_at adds
// 0x1000000 to the address it is given; elf::load maps the game there). A pointer the game itself holds is already a
// guest address; an address from the game's FILE (a function, a global) needs this added before it is read.
// (0.4.0 read the hook sites without it, saw zeros and left every game hook out: no first person, no hit vibration.)
constexpr uint32_t kGameLoadBias = 0x1000000;

// Guest memory (null for address 0 or before the runtime set it up).
template <typename T>
inline T* guest_ptr(uint32_t address) {
    if (address == 0 || g_host.mem_base == nullptr || *g_host.mem_base == nullptr) {
        return nullptr;
    }
    return reinterpret_cast<T*>(*g_host.mem_base + address);
}

}  // namespace tvr
