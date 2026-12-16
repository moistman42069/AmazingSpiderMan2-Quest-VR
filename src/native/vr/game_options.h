// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: the game's own graphics profile values (GameOptions_Android.json: shadows, draw distances, crowds,
// effects) set from the port's Performance options, handed to the game as it reads them.
//
// The game reads each value through GameOptions::GetBool / GetInt / GetFloat(key, default) (0x61a08c / 94 / 9c), which
// RedMemories' runtime already hooks (its MSAA, RTA_ScaleRatio, Culler_MultiThreaded): those addresses are theirs and
// are never hooked again. Each getter ends in the selected profile's own lookup, a tail branch the port hooks instead:
//   bool 0x634a24, int 0x633c38, float 0x634330 (r0 the profile, r1 const std::string& key, r2 the default; a float
//   comes and goes as its bits in r2 / r0: the game is softfp)
// so the runtime's answers come first and the port's only for the keys below. Read as the game starts (its options are
// set up then): changed in the headset, they apply at the next start.
#pragma once

#include "core/host.h"

namespace tvr {

bool option_bool_hook(Cpu& cpu);
bool option_int_hook(Cpu& cpu);
bool option_float_hook(Cpu& cpu);

}  // namespace tvr
