// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "core/got.h"
namespace tvr {
// Before the runtime starts (beside the GL layer's install): its sound engine's import taken. False: nothing is heard.
bool sound_feel_install(const LoadedLib& runtime);
}  // namespace tvr
