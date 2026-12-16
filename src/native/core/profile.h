// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR 0.6.0: where the game's frame time goes, in the log. The game's own thread is sampled about 200 times
// a second of its processor time (a POSIX timer on the thread's CPU clock: nothing while it waits), each sample the
// instruction it was at; every 10 seconds of play the log gets the share of each library and the hottest places.
// tools/prof_sym.py names them (RedMemories' recompiled game by the guest function, its runtime by its symbols).
#pragma once

namespace tvr::profile {

void start();                       // the calling thread, from now on (nothing if it runs already)
void stop();
bool running();
void report(int frames);            // the samples since the last report, to the log; `frames` drawn in that time

}  // namespace tvr::profile
