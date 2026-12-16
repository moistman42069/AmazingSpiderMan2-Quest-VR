// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR 0.6.1: the real size of the scene's pictures. The game believes in a 16:9 screen (its menus and HUD
// are laid out for it), but an eye's view is nearly square: squeezed into 1920x1080 it had 1.14 times the headset's
// dots across and only 0.61 of them down, so every ledge and window row was soft and crawled. The GL layer gives the
// screen-sized surfaces the scene is drawn in the eye's own shape instead, and turns the game's rectangles (viewport,
// scissor, copies) into theirs; the game sees none of it. Pure math: tests/scene_size_test.cpp.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace tvr::glx {

struct SceneSize {
    int w = 0, h = 0;
};

// As many dots as `rows` rows of a 16:9 picture have, in the eye picture's shape (eye_w x eye_h, the headset's own
// size for it), and never more than 1.25 times the eye's size each way (past it nothing is seen of them).
inline SceneSize scene_size(int rows, int eye_w, int eye_h) {
    SceneSize s;
    if (rows < 64 || eye_w < 64 || eye_h < 64) return s;
    const double dots = static_cast<double>(rows) * rows * 16.0 / 9.0;
    const double shape = std::clamp(static_cast<double>(eye_w) / eye_h, 0.5, 2.0);
    const double most = 1.25;
    const double h = std::min(std::sqrt(dots / shape), eye_h * most);
    s.h = static_cast<int>(h / 8.0 + 0.5) * 8;  // whole tiles' corners: the graphics chip's blocks
    s.w = static_cast<int>(h * shape / 8.0 + 0.5) * 8;
    // nearly the eye's own size: exactly it, so the picture goes over dot for dot and nothing softens it
    if (std::abs(s.w - eye_w) * 25 <= eye_w && std::abs(s.h - eye_h) * 25 <= eye_h) {
        s.w = eye_w;
        s.h = eye_h;
    }
    return s;
}

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
};

// A rectangle of a from_w x from_h picture on the same picture at to_w x to_h: its edges to the nearest dot, so two
// that met still meet and the whole picture stays whole; one with any size keeps at least a dot.
inline Rect scale_rect(const Rect& r, int from_w, int from_h, int to_w, int to_h) {
    if (from_w <= 0 || from_h <= 0 || (from_w == to_w && from_h == to_h)) return r;
    const auto at = [](long long v, long long to, long long from) {
        const long long n = 2 * v * to + from;  // round half up, for negatives too
        const long long d = 2 * from;
        return static_cast<int>(n >= 0 ? n / d : -((-n + d - 1) / d));
    };
    Rect o;
    o.x = at(r.x, to_w, from_w);
    o.y = at(r.y, to_h, from_h);
    o.w = at(static_cast<long long>(r.x) + r.w, to_w, from_w) - o.x;
    o.h = at(static_cast<long long>(r.y) + r.h, to_h, from_h) - o.y;
    if (r.w > 0) o.w = std::max(1, o.w);
    if (r.h > 0) o.h = std::max(1, o.h);
    if (r.w <= 0) o.w = r.w;  // (an error of the game's stays one)
    if (r.h <= 0) o.h = r.h;
    return o;
}

}  // namespace tvr::glx
