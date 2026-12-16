// SPDX-License-Identifier: GPL-3.0-or-later
// Import-table patching: a loaded library's calls to an imported function (its GOT slots, BIND_NOW and RELRO
// included) pointed at ours.
#pragma once

#include <cstdint>

namespace tvr {

struct LoadedLib {
    uintptr_t base = 0;
    const char* path = nullptr;
};

// The library containing `address` (any symbol of it).
bool find_loaded(const void* address, LoadedLib& out);

// Every slot of `lib` that imports `symbol` now holds `replacement`; the value the first held is returned in
// `original` (null: none held). Returns the number of slots changed.
int patch_import(const LoadedLib& lib, const char* symbol, void* replacement, void** original);

}  // namespace tvr
