// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdio>
#include <cstdlib>

#include "gl/scene_size.h"

using namespace tvr::glx;
int bad = 0, cases = 0;
void check(bool ok, const char* what, int a = 0, int b = 0) {
    cases++;
    if (!ok && ++bad < 20) std::printf("FAIL: %s (%d %d)\n", what, a, b);
}
int main() {
    const int rows[] = {720, 900, 1080, 1260, 1440};
    for (int r : rows) {
        const SceneSize s = scene_size(r, 1680, 1760);
        const double dots = double(s.w) * s.h, want = double(r) * r * 16 / 9;
        std::printf("%d rows: %dx%d, %.2f of the eye's dots across, %.2f down (16:9 gave %.2f and %.2f)\n", r, s.w, s.h,
                    s.w / 1680.0, s.h / 1760.0, r * 16 / 9 / 1680.0, r / 1760.0);
        check(std::abs(dots / want - 1) < (r == 1260 ? 0.06 : 0.02), "as many dots as the 16:9 picture", s.w, s.h);
        check(std::abs(double(s.w) / s.h - 1680.0 / 1760) < 0.01, "the eye's shape", s.w, s.h);
        check(s.w % 8 == 0 && s.h % 8 == 0, "whole blocks", s.w, s.h);
    }
    check(scene_size(2160, 1680, 1760).h <= 2200, "never far past the eye's size");
    check(scene_size(1260, 1680, 1760).w == 1680 && scene_size(1260, 1680, 1760).h == 1760, "the default: the eye's own size");
    check(scene_size(1080, 0, 0).w == 0, "no headset size: the game's own");
    const int gw = 1920, gh = 1080, pw = 1640, ph = 1720;
    const Rect all = scale_rect({0, 0, gw, gh}, gw, gh, pw, ph);
    check(all.x == 0 && all.y == 0 && all.w == pw && all.h == ph, "the whole picture stays whole", all.w, all.h);
    std::srand(3);
    for (int i = 0; i < 200000; i++) {
        const int x = std::rand() % 2400 - 240, y = std::rand() % 1400 - 160, w = 1 + std::rand() % 1900, h = 1 + std::rand() % 1000;
        const Rect a = scale_rect({x, y, w, h}, gw, gh, pw, ph), b = scale_rect({x + w, y, 50, h}, gw, gh, pw, ph);
        check(a.w >= 1 && a.h >= 1, "a rectangle keeps a dot", a.w, a.h);
        check(a.x + a.w == b.x || a.w == 1, "two that met still meet", a.x + a.w, b.x);
        check(std::abs(a.x - double(x) * pw / gw) <= 0.5001 && std::abs(a.y - double(y) * ph / gh) <= 0.5001, "its place", x, a.x);
    }
    const Rect same = scale_rect({3, 4, 5, 6}, gw, gh, gw, gh);
    check(same.x == 3 && same.h == 6, "the same size: untouched");
    check(scale_rect({0, 0, 0, 0}, gw, gh, pw, ph).w == 0, "empty stays empty");
    std::printf(bad ? "%d FAILED of %d\n" : "ALL PASS: %d failed of %d\n", bad, cases);
    return bad != 0;
}
