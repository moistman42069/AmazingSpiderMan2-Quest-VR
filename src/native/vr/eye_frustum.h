// SPDX-License-Identifier: GPL-3.0-or-later
// 0.6.4: each eye drawn with the GAME's own frustum from the eye's own place (the owner's 0.6.3 test: "the one that works
// best in terms of visuals is the game's own (Eye test 4) ... get it so the game's own form of rendering works, but both
// eyes properly, stereo 3D").
//
// The game's camera draws are moved to an eye by its place alone: the camera's view space shifted by the eye's offset t
// (the camera's own axes and units), then the camera's own projection P again: clip' = P T(-t) P^-1 clip. Nothing is
// turned and no field of view is changed in the game's pictures: the headset is given each picture with the camera's
// orientation and the camera's own frustum (drawn_views), and turns it to the eye itself, as it does the game's own
// picture. So all the game works out on its screen with its own projection (its passes, the sun's rays' centre, its
// scissors, whatever is placed by the screen) stays where the game put it, its margin is there for the headset's late
// turns, and an eye offset along the camera's x (level eyes) leaves the clip z and w rows as the game made them (its
// depth untouched, bit for bit). As a matrix: I + u r3^T, u = P (-t, 0), r3 = row 3 of P^-1 (a vertex's view w, as the
// draw's own depth tells it: the sky, pinned at the far plane, gets no parallax).
//
// Conventions as tasm2vr.cpp eye_from_base: the projection as gl_layer.cpp decompose() splits it (P(0,0), P(1,1) > 0),
// `forward` the view axis the camera looks along (-1 -Z, +1 +Z), `proj_y` the projection's y sign (learn_projection_y):
// a camera's direction in tracking's axes (x right, y up, z back) is (sx x, sy y, -forward z) in its view space, sx =
// -forward * proj_y, sy = proj_y. Pure functions: tools/test_camera.py mirrors them, tests/gl_stereo_test.cpp draws them.
#pragma once

#include <algorithm>
#include <cmath>

#include "core/mat.h"

namespace tvr {

// The eye's offset from the camera (metres, tracking's axes, the camera's frame) in the camera's view space (its units).
// (Under a micrometre is none: the level eyes' offset is along x alone, their y and z only a rounding's: so the z and w rows
// stay the game's exactly.)
inline void eye_offset_view(float forward, float proj_y, const float off_m[3], float scale, float t[3]) {
    const float sx = -forward * proj_y, sy = proj_y;
    const float d[3] = {sx, sy, -forward};
    for (int i = 0; i < 3; i++) t[i] = std::fabs(off_m[i]) < 1e-6f ? 0.0f : d[i] * off_m[i] * scale;
}

// The camera's view space to the eye's clip space: P T(-t) (smoother motion's base_to_clip).
inline Mat4 game_frustum_eye(const Mat4& p, float forward, float proj_y, const float off_m[3], float scale) {
    float t[3];
    eye_offset_view(forward, proj_y, off_m, scale, t);
    Mat4 m = Mat4::identity();
    for (int i = 0; i < 3; i++) m.at(i, 3) = -t[i];
    return p * m;
}

// The camera's clip space to the eye's: I + u r3^T (see above). False: P has no inverse.
inline bool game_frustum_correction(const Mat4& p, float forward, float proj_y, const float off_m[3], float scale,
                                    Mat4& out) {
    Mat4 inv;
    if (!invert(p, inv)) return false;
    float t[3];
    eye_offset_view(forward, proj_y, off_m, scale, t);
    float u[4];
    for (int i = 0; i < 4; i++) u[i] = -(p.at(i, 0) * t[0] + p.at(i, 1) * t[1] + p.at(i, 2) * t[2]);
    out = Mat4::identity();
    for (int i = 0; i < 4; i++) {
        if (u[i] == 0.0f) continue;  // (a row with nothing to add stays the game's exactly)
        for (int j = 0; j < 4; j++) out.at(i, j) += u[i] * inv.at(3, j);
    }
    for (float v : out.m) {
        if (!std::isfinite(v)) return false;
    }
    return true;
}

// The camera's own frustum in tracking's convention (left, right, up, down; radians about its forward): what its picture
// covers, the field of view the headset is given with it. A direction (X, Y, -1) of the camera is (sx X, sy Y, forward)
// in its view space; its NDC x = (P00 sx X + P02 forward) / (P32 forward): NDC -1 and 1 at the X below (either order).
inline bool game_frustum_fov(const Mat4& p, float forward, float proj_y, float fov[4]) {
    const float sx = -forward * proj_y, sy = proj_y;
    const float sw = p.at(3, 2) * forward;  // w of a point 1 ahead
    const float ax = p.at(0, 0) * sx, ay = p.at(1, 1) * sy;
    if (!(sw > 1e-6f) || !(std::fabs(ax) > 1e-6f) || !(std::fabs(ay) > 1e-6f)) return false;
    const float cx = p.at(0, 2) * forward, cy = p.at(1, 2) * forward;
    const float x0 = (-sw - cx) / ax, x1 = (sw - cx) / ax;
    const float y0 = (-sw - cy) / ay, y1 = (sw - cy) / ay;
    fov[0] = std::atan(std::min(x0, x1));
    fov[1] = std::atan(std::max(x0, x1));
    fov[2] = std::atan(std::max(y0, y1));
    fov[3] = std::atan(std::min(y0, y1));
    const float lim = 1.55f;  // (89 degrees)
    for (int i = 0; i < 4; i++) {
        if (!std::isfinite(fov[i]) || std::fabs(fov[i]) > lim) return false;
    }
    return fov[1] > fov[0] && fov[2] > fov[3];
}

}  // namespace tvr
