// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/host.h"

#include <dlfcn.h>

#include <cstdio>
#include <cstring>

#include "core/host_offsets.h"
#include "core/log.h"

namespace tvr {

Host g_host;

namespace {

template <typename T>
T checked(uintptr_t offset, const uint8_t (&head)[16], const char* name) {
    const auto* code = reinterpret_cast<const uint8_t*>(g_host.lib.base + offset);
    if (std::memcmp(code, head, sizeof head) != 0) {
        LOGE("host: %s is not the code expected (another runtime build): what uses it is off", name);
        return nullptr;
    }
    return reinterpret_cast<T>(g_host.lib.base + offset);
}

}  // namespace

bool host_open(const char* library, char* why, int why_size) {
    g_host.handle = dlopen(library, RTLD_NOW | RTLD_LOCAL);
    if (g_host.handle == nullptr) {
        std::snprintf(why, why_size, "dlopen(%s): %s", library, dlerror());
        return false;
    }
    g_host.jni_onload = reinterpret_cast<jint (*)(JavaVM*, void*)>(dlsym(g_host.handle, "JNI_OnLoad"));
    g_host.natives = static_cast<NativeMethod*>(dlsym(g_host.handle, "kNativeMethods"));
    auto* count = static_cast<unsigned long*>(dlsym(g_host.handle, "kNativeMethodCount"));
    g_host.game_hooks_install = dlsym(g_host.handle, "_ZN10game_hooks7installEPFvbES1_");
    if (g_host.jni_onload == nullptr || g_host.natives == nullptr || count == nullptr) {
        std::snprintf(why, why_size, "%s lacks JNI_OnLoad or its native table", library);
        return false;
    }
    g_host.native_count = static_cast<long>(*count);
    if (!find_loaded(reinterpret_cast<void*>(g_host.jni_onload), g_host.lib)) {
        std::snprintf(why, why_size, "dladdr failed for %s", library);
        return false;
    }
    if (reinterpret_cast<uintptr_t>(g_host.jni_onload) != g_host.lib.base + host_offsets::jni_onload) {
        LOGE("host: JNI_OnLoad is at +0x%lx, not +0x%lx: another runtime build; the game runs, VR hooks are off",
             static_cast<unsigned long>(reinterpret_cast<uintptr_t>(g_host.jni_onload) - g_host.lib.base),
             static_cast<unsigned long>(host_offsets::jni_onload));
        return true;
    }
    using namespace host_offsets;
    g_host.mem_base = reinterpret_cast<uint8_t**>(g_host.lib.base + mem_g_base);
    g_host.install_at = checked<void (*)(uint32_t, const char*, GuestHook)>(hooks_install_at, hooks_install_at_head,
                                                                             "hooks::install_at");
    g_host.jit_regs = checked<uint32_t* (*)(void*)>(jit_regs, jit_regs_head, "Jit::Regs");
    g_host.jit_ext_regs = checked<uint32_t* (*)(void*)>(jit_ext_regs, jit_ext_regs_head, "Jit::ExtRegs");
    g_host.cpu_call = checked<uint32_t (*)(uint32_t, const uint32_t*, unsigned long)>(cpu_call, cpu_call_head,
                                                                                            "Cpu::call");
    g_host.cpu_current = checked<Cpu* (*)()>(cpu_current, cpu_current_head, "Cpu::current");
    g_host.cpu_has_current = checked<bool (*)()>(cpu_has_current, cpu_has_current_head, "Cpu::has_current");
    LOGI("host: %s at %p, %ld natives", g_host.lib.path, reinterpret_cast<void*>(g_host.lib.base), g_host.native_count);
    return true;
}

void* host_native(const char* class_name, const char* name) {
    for (long i = 0; i < g_host.native_count; i++) {
        const NativeMethod& m = g_host.natives[i];
        if (std::strcmp(m.class_name, class_name) == 0 && std::strcmp(m.name, name) == 0) {
            return m.fn;
        }
    }
    return nullptr;
}

uint32_t* guest_regs(Cpu& cpu) {
    void* jit = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(&cpu) + 0x10);
    return g_host.jit_regs(jit);
}

float* guest_sregs(Cpu& cpu) {
    void* jit = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(&cpu) + 0x10);
    return reinterpret_cast<float*>(g_host.jit_ext_regs(jit));
}

}  // namespace tvr
