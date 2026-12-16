// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: when a cutscene goes to the screen and back (src/native/vr/cutscene.cpp), on the PC.
// Build and run: python -I tools/test_cutscene.py (clang++ from LLVM for Windows). Exit 0 when every case holds.
#include <cmath>
#include <cstdio>
#include <functional>

#include "vr/cutscene.h"

using namespace tvr;

static int g_failed = 0;
static void check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_failed++;
}

struct Run {
    int entered = 0, left = 0, frames = 0, black = 0, around = 0, gap = 0, both = 0;
    double enter_at = -1, left_at = -1, first_shown = -1, seconds = 0;
    bool shown_in_play = false;  // a play frame while the cutscene played
};

// 36 frames a second for `length` seconds, the game's state from `at`; `around` (0.6.2): the option around him in 3D,
// from `around_at` on (a change while one plays: the option is live)
static Run run(double length, const std::function<CutsceneRead(double)>& at, bool around = false,
               double around_at = 0) {
    Cutscene c;
    Run r;
    for (int i = 0; i / 36.0 < length; i++) {
        const double t = 100.0 + i / 36.0;
        const CutsceneRead in = at(i / 36.0);
        const bool a = around ? i / 36.0 >= around_at : i / 36.0 < around_at;
        const CutsceneView v = c.update(in, t, a);
        if (v.entered) r.entered++, r.enter_at = t - 100.0;
        if (v.left) r.left++, r.left_at = t - 100.0, r.seconds = v.seconds;
        if (v.screen) r.frames++;
        if (v.around) r.around++;
        if (v.gap) r.gap++;
        if (v.screen && v.around) r.both++;
        if (v.black) r.black++;
        if ((v.screen || v.around) && !v.black && r.first_shown < 0) r.first_shown = t - 100.0;
        if (in.playing && !v.screen && !v.around) r.shown_in_play = true;
    }
    return r;
}

int main() {
    const auto playing = [](double from, double to) {
        return [=](double t) { return CutsceneRead{t >= from && t < to, false}; };
    };
    Run r = run(20, playing(2, 10));
    check(r.entered == 1 && r.left == 1, "a cutscene: to the screen once and back once");
    check(std::fabs(r.enter_at - 2.0) < 0.03 && !r.shown_in_play, "... at its first frame, none of it from his head");
    check(r.left_at >= 10.25 && r.left_at <= 10.36, "... and back 0.3 s after its end");
    check(r.black >= 3 && r.black <= 5 && r.first_shown - r.enter_at >= 0.08, "... a tenth of a second black first");
    check(std::fabs(r.seconds - (r.left_at - r.enter_at)) < 1e-6, "... its length told");

    r = run(10, playing(2, 2.1));
    check(r.entered == 1 && r.left == 1 && r.left_at - r.enter_at >= 1.0 && r.left_at - r.enter_at < 1.05,
          "one skipped as it starts: the screen stays a second, no flicker");

    r = run(20, [](double t) { return CutsceneRead{(t >= 2 && t < 6) || (t >= 6.2 && t < 9), false}; });
    check(r.entered == 1 && r.left == 1 && r.left_at > 9.2, "two in a row with a short gap: one stay on the screen");

    r = run(20, [](double t) { return CutsceneRead{(t >= 2 && t < 6) || (t >= 8 && t < 12), false}; });
    check(r.entered == 2 && r.left == 2, "two with play between them: play comes back between them");

    r = run(20, [](double t) { return CutsceneRead{false, t >= 2 && t < 6}; });
    check(r.entered == 0 && r.frames == 0, "a finisher's camera: never to the screen");

    r = run(5, playing(0, 99));
    check(r.entered == 1 && r.left == 0, "one that plays on: the screen stays");

    // 0.6.2: around him in 3D (option "cutscenes" 0)
    r = run(20, playing(2, 10), true);
    check(r.entered == 1 && r.left == 1 && r.frames == 0 && r.both == 0, "around him: begun and ended once, never the screen");
    check(std::fabs(r.enter_at - 2.0) < 0.03 && !r.shown_in_play && r.black == 0,
          "... at its first frame, none of it from his head, shown at once (the port's fade, not the screen's black)");
    check(r.left_at >= 10.05 && r.left_at <= 10.13, "... play back a tenth of a second after its flag clears");
    check(r.gap >= 3 && r.gap <= 4, "... the frames between its flag down and play are the gap (kept black)");

    r = run(10, playing(2, 2.1), true);
    check(r.entered == 1 && r.left == 1 && r.left_at - r.enter_at < 0.2, "around him, one skipped as it starts: play at once");

    r = run(20, [](double t) { return CutsceneRead{(t >= 2 && t < 6) || (t >= 6.06 && t < 9), false}; }, true);
    check(r.entered == 1 && r.left == 1, "around him, the next one two frames later: one, never a frame of play between");

    r = run(20, [](double t) { return CutsceneRead{(t >= 2 && t < 6) || (t >= 6.5 && t < 9), false}; }, true);
    check(r.entered == 2 && r.left == 2, "around him, two with play between: play between them");

    r = run(20, [](double t) { return CutsceneRead{false, t >= 2 && t < 6}; }, true);
    check(r.entered == 0 && r.around == 0, "around him: a finisher's camera stays play");

    r = run(20, playing(2, 10), true, 5.0);
    check(r.entered == 1 && r.left == 1 && r.frames > 0 && r.around > 0 && r.both == 0 && !r.shown_in_play,
          "the option changed while one plays (screen to 3D): one cutscene, shown one way at a time");
    r = run(20, playing(2, 10), false, 5.0);
    check(r.entered == 1 && r.left == 1 && r.frames > 0 && r.around > 0 && r.left_at >= 10.25,
          "... and 3D to the screen: the screen's own end (0.3 s after)");

    check(std::fabs(cutscene_screen_height(3.2f, 1920, 1080, false) - 1.8f) < 1e-5f, "a 16:9 picture: 16:9");
    check(std::fabs(cutscene_screen_height(3.0f, 1440, 1440, false) - 3.0f) < 1e-5f, "a square picture: square");
    check(std::fabs(cutscene_screen_height(3.2f, 1440, 1440, true) - 1.8f) < 1e-5f, "... 16:9 where its content is");
    check(std::fabs(cutscene_screen_height(3.2f, 0, 0, false) - 1.8f) < 1e-5f, "no picture yet: 16:9, no division by 0");
    std::printf(g_failed == 0 ? "cutscene: every case holds\n" : "cutscene: %d FAILED\n", g_failed);
    return g_failed == 0 ? 0 : 1;
}
