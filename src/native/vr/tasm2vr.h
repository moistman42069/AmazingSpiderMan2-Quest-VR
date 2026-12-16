// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: the headset side. The game's step() (GL2JNILib.step, once a frame on its GL thread) is ours: it waits
// for the headset's frame, gives the game the Touch controllers as its gamepad and the pointer as its touchscreen, runs
// the game's step with each eye's camera, and sends the pictures to the headset.
#pragma once

#include <jni.h>

namespace tvr::vr {

// After the runtime's JNI_OnLoad (its natives registered): ours over GL2JNILib's step, resize, init and initGL.
bool on_load(JavaVM* vm, JNIEnv* env);

}  // namespace tvr::vr
