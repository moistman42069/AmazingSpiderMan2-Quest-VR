// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: libtasm2.so, the library the game's Java loads. RedMemories' runtime is beside it as libtasmr.so; this
// opens it, puts the port's layers in front of it (its GL calls, its game-hook installer) and runs its JNI_OnLoad, then
// takes over the natives VR needs.
#include <dlfcn.h>
#include <android/log.h>
#include <jni.h>

#include <cstdlib>
#include <string>

#include "audio/sound_feel_hook.h"
#include "core/crash.h"
#include "core/host.h"
#include "core/log.h"
#include "game/guest.h"
#include "gl/gl_layer.h"
#include "vr/settings.h"
#include "vr/tasm2vr.h"

#ifndef TASM2VR_VERSION
#define TASM2VR_VERSION "dev"
#endif

namespace {

std::string own_dir() {
    Dl_info info{};
    if (dladdr(reinterpret_cast<void*>(&own_dir), &info) == 0 || info.dli_fname == nullptr) {
        return {};
    }
    std::string path = info.dli_fname;
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

}  // namespace

extern "C" JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void* reserved) {
    using namespace tvr;
    // The runtime's frame limiter (16 ms unless told) would hold frames the headset paces: xrWaitFrame does it.
    setenv("DEBUG_ASM2_MAXFPS", "1000", 1);
    settings_load();
    if (!log_open(g_settings.folder.c_str()) && !log_open(g_settings.data_folder.c_str())) {
        __android_log_print(ANDROID_LOG_WARN, "TASM2VR", "no log file: logcat only");
    }
    LOGI("TASM2 Quest VR %s starting", TASM2VR_VERSION);
    // the crash record first in line, before the runtime (its fault handler) is loaded: it hands on what it cannot handle
    crash::install(log_folder() != nullptr ? log_folder() : g_settings.data_folder.c_str());
    crash::set_phase("loading the game's runtime");

    const std::string dir = own_dir();
    const std::string runtime = dir + "/libtasmr.so";
    char why[256] = {};
    if (!host_open(runtime.c_str(), why, sizeof why)) {
        LOGE("the game's runtime (%s) could not be opened: %s", runtime.c_str(), why);
        return JNI_ERR;
    }
    crash::adopt();
    crash::interpose(g_host.lib);
    if (!glx::install(g_host.lib)) {
        LOGW("the GL layer is not in: the game runs on the big screen only");
    }
    sound_feel_install(g_host.lib);  // 0.6.3: the game's blows and blasts, heard, are felt
    if (!guest::interpose(g_host.lib)) {
        LOGW("the game's hooks are not the port's: no game events");
    }
    crash::set_phase("the runtime's JNI_OnLoad (it loads the game)");
    const jint version = g_host.jni_onload(vm, reserved);
    crash::adopt();
    crash::set_phase("the game starting (Java)");
    if (version < 0) {
        LOGE("the runtime's JNI_OnLoad failed (%d)", version);
        return version;
    }
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK || env == nullptr) {
        LOGE("no JNIEnv after the runtime's JNI_OnLoad");
        return version;
    }
    if (!vr::on_load(vm, env)) {
        LOGE("VR is off: the game runs as it is");
    }
    return version;
}
