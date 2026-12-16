// SPDX-License-Identifier: GPL-3.0-or-later
// The hand touch (src/native/vr/overlay.cpp, built with TVR_OVERLAY_NO_GL) against made-up depth: a wall, a floor, a
// corner, his own hand in front of them, the depth copy flipped as the game's scene has it, and bad input. Each frame
// runs as tasm2vr.cpp runs it: touch_adjust (both hands), then prepare (begin, then the answers a frame late: take),
// then probe (ask). The depth is "drawn" here by casting each probe's ray at the scene.
// Run: python -I tools/test_touch.py
#include <cmath>
#include <cstdio>
#include <vector>

#include "vr/overlay.h"

using quest::Pose;
using quest::Quat;
using quest::Vec3;
using tvr::DepthSpace;
using tvr::HandInput;
using tvr::Overlay;
using tvr::OverlayFrame;

namespace {

int g_fail = 0, g_pass = 0;
void check(bool ok, const char* what) {
    if (ok) {
        g_pass++;
    } else {
        g_fail++;
        std::printf("FAIL: %s\n", what);
    }
}

float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Vec3 unit(Vec3 a) { return a * (1.0f / quest::length(a)); }
bool finite(Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// The quaternion of the rotation whose columns are x, y, z.
Quat from_axes(Vec3 x, Vec3 y, Vec3 z) {
    const float m00 = x.x, m10 = x.y, m20 = x.z, m01 = y.x, m11 = y.y, m21 = y.z, m02 = z.x, m12 = z.y, m22 = z.z;
    const float tr = m00 + m11 + m22;
    Quat q;
    if (tr > 0) {
        const float s = std::sqrt(tr + 1.0f) * 2;
        q = {(m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25f * s};
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2;
        q = {0.25f * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s};
    } else if (m11 > m22) {
        const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2;
        q = {(m01 + m10) / s, 0.25f * s, (m12 + m21) / s, (m02 - m20) / s};
    } else {
        const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2;
        q = {(m02 + m20) / s, (m12 + m21) / s, 0.25f * s, (m10 - m01) / s};
    }
    return q;
}

// A grip that puts hand h's wrist at `wrist`, its fingers along `fingers` and the back of the hand along `back`.
Pose hand_pose(int h, Vec3 wrist, Vec3 fingers, Vec3 back) {
    fingers = unit(fingers);
    back = unit(back - fingers * dot(back, fingers));
    const Vec3 gx = h == 0 ? back * -1.0f : back;  // the left grip's +X is out of its palm (hand_in_grip's mirror)
    const Vec3 gy = fingers * -1.0f;
    Pose p;
    p.orientation = from_axes(gx, gy, cross(gx, gy));
    p.position = {0, 0, 0};
    Vec3 w, f, b;
    tvr::glove_frame(p, h == 0, w, f, b);
    p.position = wrist - w;
    return p;
}

// ---- the made-up scene (tracking, metres)
struct Surface {
    Vec3 at, n;
    // where it is (a wall stands on the floor, the floor ends at the wall): kept where dot(lim_n, p - lim_at) >= 0
    bool limited = false;
    Vec3 lim_at, lim_n;
};
struct Ball {
    Vec3 c;
    float r;
};
struct Scene {
    std::vector<Surface> s;
    std::vector<Ball> b;  // his own hands as the game drew them
    bool flip_x = false, flip_y = false;  // how the scene's depth copy lies against the eye's picture
    bool nan = false;
};

constexpr float kNearU = 5.0f, kFarU = 100000.0f, kScale = 100.0f;  // the game's projection (game units)

void fill_space(DepthSpace& d, const Pose& eye, bool flip_x, bool flip_y) {
    d.valid = true;
    d.eye = eye;
    d.fov[0] = -0.90f, d.fov[1] = 0.80f, d.fov[2] = 0.85f, d.fov[3] = -0.95f;
    d.p22 = -(kFarU + kNearU) / (kFarU - kNearU);
    d.p23 = -2.0f * kFarU * kNearU / (kFarU - kNearU);
    d.p32 = -1.0f;
    d.p33 = 0.0f;
    d.forward = -1.0f;
    d.scale = kScale;
    d.depth_texture = 1;
    d.flip_x = flip_x;
    d.flip_y = flip_y;
}

// The window depth the scene shows at (u, v) as the depth texture has it (encoded in three bytes, as kProbeFs does).
float draw_depth(const Scene& sc, const DepthSpace& d, float u, float v) {
    if (sc.nan) return std::nanf("");
    if (sc.flip_x) u = 1.0f - u;
    if (sc.flip_y) v = 1.0f - v;
    const float tl = std::tan(d.fov[0]), tr = std::tan(d.fov[1]), tu = std::tan(d.fov[2]), td = std::tan(d.fov[3]);
    const float x = tl + u * (tr - tl), y = td + v * (tu - td);
    const Vec3 ray = quest::rotate(d.eye.orientation, Vec3{x, y, -1.0f});  // along the view: 1 a metre
    const Vec3 e = d.eye.position;
    float best = 1e9f;
    for (const Surface& s : sc.s) {
        const float den = dot(s.n, ray);
        if (std::fabs(den) < 1e-6f) continue;
        const float t = dot(s.n, s.at - e) / den;
        if (t <= 0.01f) continue;
        const Vec3 p = e + ray * t;
        if (s.limited && dot(s.lim_n, p - s.lim_at) < 0) continue;
        best = std::min(best, t);
    }
    for (const Ball& b : sc.b) {
        // |e + ray t - c|^2 = r^2
        const Vec3 o = e - b.c;
        const float A = dot(ray, ray), B = 2 * dot(o, ray), C = dot(o, o) - b.r * b.r;
        const float disc = B * B - 4 * A * C;
        if (disc < 0) continue;
        const float t = (-B - std::sqrt(disc)) / (2 * A);
        if (t > 0.01f) best = std::min(best, t);
    }
    if (best > 1e8f) return 1.0f;  // nothing drawn
    const float vz = -best * kScale;
    const float ndc = (d.p22 * vz + d.p23) / (d.p32 * vz + d.p33);
    float w = std::min(std::max(ndc * 0.5f + 0.5f, 0.0f), 0.9999999f);
    // kProbeFs's packing and prepare's unpacking
    float e0 = w - std::floor(w), e1 = w * 255.0f - std::floor(w * 255.0f), e2 = w * 65025.0f - std::floor(w * 65025.0f);
    e0 -= e1 / 255.0f;
    e1 -= e2 / 255.0f;
    const int b0 = (int)std::lround(e0 * 255.0f), b1 = (int)std::lround(e1 * 255.0f), b2 = (int)std::lround(e2 * 255.0f);
    return b0 / 255.0f + b1 / 65025.0f + b2 / 16581375.0f;
}

// One test's run: the hands as tracked each frame, the scene; `frames` frames.
struct Run {
    Overlay ov;
    Scene sc;
    Pose eye;
    bool depth = true, touch = true, web = false;
    HandInput tracked[2];
    HandInput shown[2];
    tvr::OverlayTouch last;
    int started[2] = {0, 0};
    float uv[Overlay::kSets][Overlay::kProbeMax][2];
    int asked[Overlay::kSets] = {0, 0, 0};
    float answer[Overlay::kSets][Overlay::kProbeMax];
    bool pending[Overlay::kSets] = {false, false, false};
    int slot = 0;
    bool space_flip_x = false, space_flip_y = false;
    float back = -0.1f;  // fingers bent back at most this far (set_back_bend: tasm2vr.cpp's -0.1, session 16)
    std::vector<tvr::BodyCapsule> body;  // his posed limbs as tasm2vr's overlay_body gives them (0.6.0)
    tvr::WorldFromRoom world;  // the room in the game's world this frame (0.6.0: first person)

    void frame() {
        ov.set_back_bend(back);
        for (int h = 0; h < 2; h++) {
            shown[h] = tracked[h];
            ov.touch_adjust(h, shown[h]);  // the main loop (before the game's frame)
        }
        OverlayFrame f;
        for (int h = 0; h < 2; h++) f.hand[h] = tracked[h];
        f.touch = touch;
        for (int h = 0; h < 2 && web; h++) {
            f.web_ray[h].on = true;
            f.web_ray[h].id = 1 + h;
            f.web_ray[h].from = Vec3{h == 0 ? -0.2f : 0.2f, -0.3f, -0.3f};
            f.web_ray[h].dir = unit(Vec3{0, 0.3f, -1});
        }
        for (const tvr::BodyCapsule& c : body) {
            if (f.body_count < tvr::kBodyCapsuleMax) f.body[f.body_count++] = c;
        }
        f.world = world;
        if (depth) fill_space(f.depth, eye, space_flip_x, space_flip_y);
        last = ov.begin(f);  // prepare: begin, then the answers in (the last frame's)
        for (int h = 0; h < 2; h++) started[h] += last.started[h] ? 1 : 0;
        for (int k = 0; k < Overlay::kSets; k++) {
            if (!pending[k]) continue;
            ov.take(k, answer[k]);
            pending[k] = false;
        }
        // probe: this frame's (answered on the next)
        const int n = ov.ask(slot, f, uv[slot]);
        asked[slot] = n;
        if (n > 0) {
            for (int i = 0; i < n; i++) answer[slot][i] = draw_depth(sc, f.depth, uv[slot][i][0], uv[slot][i][1]);
            pending[slot] = true;
        }
        slot = (slot + 1) % Overlay::kSets;
    }
    void frames(int n) {
        for (int i = 0; i < n; i++) frame();
    }
};

Pose eye_looking(Vec3 at, float pitch) {  // pitch: down below 0
    Pose p;
    p.position = at;
    p.orientation = Quat{std::sin(pitch * 0.5f), 0, 0, std::cos(pitch * 0.5f)};
    return p;
}

HandInput hand(int h, Vec3 wrist, Vec3 fingers, Vec3 back, float curl) {
    HandInput hi;
    hi.valid = true;
    hi.grip = hand_pose(h, wrist, fingers, back);
    for (float& c : hi.curl) c = curl;
    return hi;
}

void wrist_frame(const HandInput& hi, int h, Vec3& w, Vec3& f, Vec3& b) { tvr::glove_frame(hi.grip, h == 0, w, f, b); }

bool all_finite(const HandInput& hi) {
    if (!finite(hi.grip.position)) return false;
    for (float c : hi.curl)
        if (!std::isfinite(c) || c < -0.5f || c > 1) return false;
    return true;
}

// ---- the cases

void test_frame_math() {
    // the grip the tests build gives the frame asked for
    for (int h = 0; h < 2; h++) {
        const HandInput hi = hand(h, {0.1f, -0.2f, -0.4f}, {0, 1, 0}, {0, 0, 1}, 0);
        Vec3 w, f, b;
        wrist_frame(hi, h, w, f, b);
        check(quest::length(w - Vec3{0.1f, -0.2f, -0.4f}) < 1e-4f, "frame: the wrist where asked");
        check(dot(f, Vec3{0, 1, 0}) > 0.999f, "frame: the fingers where asked");
        check(dot(b, Vec3{0, 0, 1}) > 0.999f, "frame: the back of the hand where asked");
    }
}

void test_no_depth() {
    Run r;
    r.eye = eye_looking({0, 0, 0}, 0);
    r.depth = false;
    r.sc.s.push_back({{0, 0, -0.45f}, {0, 0, 1}});
    r.tracked[1] = hand(1, {0.15f, -0.1f, -0.43f}, {0, 1, 0}, {0, 0, 1}, 0.3f);
    r.frames(6);
    check(quest::length(r.shown[1].grip.position - r.tracked[1].grip.position) == 0.0f, "no depth: the hand as tracked");
    check(r.shown[1].curl[2] == r.tracked[1].curl[2], "no depth: the curls as given");
    check(r.ov.solids_at(1).n == 0, "no depth: no surface");
    check(r.started[1] == 0, "no depth: no tick");
}

// A wall 45 cm ahead; the right palm flat against it, the controller 5 cm into it.
void test_wall(bool fx, bool fy) {
    Run r;
    r.eye = eye_looking({0, 0, 0}, 0);
    r.sc.flip_x = r.space_flip_x = fx;
    r.sc.flip_y = r.space_flip_y = fy;
    const float wall = -0.45f;
    r.sc.s.push_back({{0, 0, wall}, {0, 0, 1}});
    // the palm faces the wall (the back of the hand toward the eye), fingers up
    const float into = 0.05f;
    r.tracked[1] = hand(1, {0.12f, -0.12f, wall + 0.013f - into}, {0, 1, 0}, {0, 0, 1}, 0.0f);
    r.frames(2);
    // his hand as the game drew it (where touch_adjust put it), in front of the wall
    Vec3 w, f, b;
    for (int i = 0; i < 8; i++) {
        wrist_frame(r.shown[1], 1, w, f, b);
        r.sc.b.assign(1, Ball{w + f * 0.06f, 0.045f});
        r.frame();
    }
    const auto& so = r.ov.solids_at(1);
    char what[160];
    std::snprintf(what, sizeof what, "wall (flips %d %d): a plane found", fx, fy);
    check(so.n >= 1, what);
    if (so.n >= 1) {
        std::snprintf(what, sizeof what, "wall (flips %d %d): its normal toward the eye (%.3f %.3f %.3f)", fx, fy,
                      so.p[0].n.x, so.p[0].n.y, so.p[0].n.z);
        check(so.p[0].n.z > 0.995f, what);
        std::snprintf(what, sizeof what, "wall (flips %d %d): at the wall (%.4f)", fx, fy, so.p[0].at.z);
        check(std::fabs(so.p[0].at.z - wall) < 0.005f, what);
    }
    wrist_frame(r.shown[1], 1, w, f, b);
    const Vec3 face = w - b * 0.013f;  // the palm's skin at the wrist
    const Vec3 push = r.ov.push_of(1);
    std::snprintf(what, sizeof what, "wall (flips %d %d): the palm rests on it (palm skin %.1f mm off; push %.1f %.1f %.1f mm)",
                  fx, fy, (face.z - wall) * 1000, push.x * 1000, push.y * 1000, push.z * 1000);
    check(face.z - wall > 0.003f && face.z - wall < 0.04f, what);
    check(push.z > into - 0.01f && std::fabs(push.x) < 0.002f && std::fabs(push.y) < 0.002f,
          "wall: pushed straight out of it");
    check(all_finite(r.shown[1]), "wall: finite");
    check(r.ov.own_points(1) > 0, "wall: his own hand's points left out");
    check(r.started[1] == 1, "wall: one tick");
    check(r.last.touching[1], "wall: touching");
    // the left hand (untracked) untouched
    check(r.ov.solids_at(0).n == 0, "wall: no surface at the hand not tracked");

    // pulled back 20 cm: free, the hand as tracked again
    r.tracked[1] = hand(1, {0.12f, -0.12f, wall + 0.25f}, {0, 1, 0}, {0, 0, 1}, 0.0f);
    r.sc.b.clear();
    r.frames(10);
    check(quest::length(r.shown[1].grip.position - r.tracked[1].grip.position) < 1e-3f, "wall: free again, as tracked");
    check(!r.last.touching[1], "wall: free again, not touching");
}

// No bend back (set_back_bend not called: curls 0..1): the palm pushed into the wall rests on it, never in it, never
// a curl below 0. (Session 16: skin_ik's curl 0 is now straight, flat in the palm's plane, the thumb level with it, so
// the open hand lies on the wall as with a bend back; it stood on its fingertips when curl 0 was the bind's ~40 degree
// bend. It rests 24 mm off at the wrist: his little finger's root is 2 cm under the palm's middle in his skeleton, the
// hand's arch. The bound, 3..90 mm, kept.)
void test_wall_no_back() {
    Run r;
    r.back = 0.0f;
    r.eye = eye_looking({0, 0, 0}, 0);
    const float wall = -0.45f;
    r.sc.s.push_back({{0, 0, wall}, {0, 0, 1}});
    const float into = 0.05f;
    r.tracked[1] = hand(1, {0.12f, -0.12f, wall + 0.013f - into}, {0, 1, 0}, {0, 0, 1}, 0.0f);
    Vec3 w, f, b;
    for (int i = 0; i < 10; i++) {
        wrist_frame(r.shown[1], 1, w, f, b);
        r.sc.b.assign(1, Ball{w + f * 0.06f, 0.045f});
        r.frame();
    }
    wrist_frame(r.shown[1], 1, w, f, b);
    const Vec3 face = w - b * 0.013f;
    char what[160];
    std::snprintf(what, sizeof what, "no back bend: resting on it, the palm %.1f mm off (3..90)", (face.z - wall) * 1000);
    check(face.z - wall > 0.003f && face.z - wall < 0.09f, what);
    bool none_below = true;
    for (float c : r.shown[1].curl) none_below = none_below && c >= 0.0f && c <= 1.0f;
    check(none_below, "no back bend: curls within 0..1");
}

// The depth copy flipped but not said so: the surface comes out wrong (why A1's flips matter).
void test_flip_matters() {
    Run r;
    r.eye = eye_looking({0, 0, 0}, -0.6f);
    r.sc.flip_y = true;
    r.space_flip_y = false;
    const float floor_y = -0.6f;
    r.sc.s.push_back({{0, floor_y, 0}, {0, 1, 0}});
    r.tracked[1] = hand(1, {0.15f, floor_y + 0.013f - 0.04f, -0.40f}, {0, 0, -1}, {0, 1, 0}, 0.0f);
    r.frames(10);
    const auto& so = r.ov.solids_at(1);
    const bool right = so.n >= 1 && so.p[0].n.y > 0.99f && std::fabs(so.p[0].at.y - floor_y) < 0.01f;
    check(!right, "flip: an unflipped read of a flipped copy does not find the floor");
}

// The floor 60 cm under the eyes, looking down; the right palm pressed 4 cm into it.
void test_floor(bool fy) {
    Run r;
    r.eye = eye_looking({0, 0, 0}, -0.7f);
    r.sc.flip_y = r.space_flip_y = fy;
    const float floor_y = -0.6f;
    r.sc.s.push_back({{0, floor_y, 0}, {0, 1, 0}});
    const float into = 0.04f;
    r.tracked[1] = hand(1, {0.15f, floor_y + 0.013f - into, -0.40f}, {0, 0, -1}, {0, 1, 0}, 0.1f);
    Vec3 w, f, b;
    for (int i = 0; i < 10; i++) {
        wrist_frame(r.shown[1], 1, w, f, b);
        r.sc.b.assign(1, Ball{w + f * 0.06f, 0.045f});
        r.frame();
    }
    const auto& so = r.ov.solids_at(1);
    char what[160];
    std::snprintf(what, sizeof what, "floor (flip %d): a plane, up (%d, %.3f)", fy, so.n, so.n ? so.p[0].n.y : 0.0f);
    check(so.n >= 1 && so.p[0].n.y > 0.995f, what);
    wrist_frame(r.shown[1], 1, w, f, b);
    const Vec3 face = w - b * 0.013f;
    std::snprintf(what, sizeof what, "floor (flip %d): the palm rests on it (%.1f mm)", fy, (face.y - floor_y) * 1000);
    check(face.y - floor_y > 0.003f && face.y - floor_y < 0.04f, what);
    check(all_finite(r.shown[1]), "floor: finite");
}

// The floor and a wall meeting 50 cm ahead: the hand pushed into both comes out of both.
void test_corner() {
    Run r;
    r.eye = eye_looking({0, 0, 0}, -0.6f);
    const float floor_y = -0.6f, wall = -0.5f;
    Surface fl{{0, floor_y, 0}, {0, 1, 0}};
    fl.limited = true, fl.lim_at = {0, 0, wall}, fl.lim_n = {0, 0, 1};  // the floor this side of the wall
    Surface wl{{0, 0, wall}, {0, 0, 1}};
    wl.limited = true, wl.lim_at = {0, floor_y, 0}, wl.lim_n = {0, 1, 0};  // the wall above the floor
    r.sc.s = {fl, wl};
    // the fist into the corner: knuckles toward the wall, palm down
    r.tracked[1] = hand(1, {0.10f, floor_y + 0.005f, wall + 0.06f}, {0, 0, -1}, {0, 1, 0}, 1.0f);
    Vec3 w, f, b;
    for (int i = 0; i < 12; i++) {
        wrist_frame(r.shown[1], 1, w, f, b);
        r.sc.b.assign(1, Ball{w + f * 0.05f, 0.04f});
        r.frame();
    }
    const auto& so = r.ov.solids_at(1);
    char what[200];
    std::snprintf(what, sizeof what, "corner: two planes, not an edge (n %d, convex %d, points %d, own %d, n0 %.2f %.2f %.2f)", so.n, (int)so.convex, so.points, r.ov.own_points(1), so.p[0].n.x, so.p[0].n.y, so.p[0].n.z);
    check(so.n == 2 && !so.convex, what);
    // every part of the hand out of both: the wrist's palm side above the floor, the fist's front off the wall
    wrist_frame(r.shown[1], 1, w, f, b);
    const Vec3 face = w - b * 0.013f, front = w + f * 0.11f;
    std::snprintf(what, sizeof what, "corner: out of the floor (%.1f mm) and the wall (%.1f mm)",
                  (face.y - floor_y) * 1000, (front.z - wall) * 1000);
    check(face.y - floor_y > 0.002f && front.z - wall > -0.005f, what);
    check(all_finite(r.shown[1]), "corner: finite");
}

// Fingers pointed at the wall, the palm well off it: the hand stops at the fingertips.
void test_poke() {
    Run r;
    r.eye = eye_looking({0, 0, 0}, 0);
    const float wall = -0.45f;
    r.sc.s.push_back({{0, 0, wall}, {0, 0, 1}});
    r.tracked[1] = hand(1, {0.12f, -0.12f, wall + 0.17f}, {0, 0, -1}, {0, 1, 0}, 0.0f);  // fingertips ~3 cm in
    Vec3 w, f, b;
    for (int i = 0; i < 10; i++) {
        wrist_frame(r.shown[1], 1, w, f, b);
        r.sc.b.assign(1, Ball{w + f * 0.06f, 0.045f});
        r.frame();
    }
    const Vec3 push = r.ov.push_of(1);
    char what[160];
    std::snprintf(what, sizeof what, "poke: the hand held back at the fingertips (push %.1f mm)", push.z * 1000);
    check(push.z > 0.015f && push.z < 0.06f, what);
    check(all_finite(r.shown[1]), "poke: finite");
}

// The palm laid on the floor with the fingers half curled: they straighten to lie on it (bent against it).
void test_fingers_bend() {
    Run r;
    r.eye = eye_looking({0, 0, 0}, -0.7f);
    const float floor_y = -0.6f;
    r.sc.s.push_back({{0, floor_y, 0}, {0, 1, 0}});
    r.tracked[1] = hand(1, {0.15f, floor_y + 0.016f, -0.40f}, {0, 0, -1}, {0, 1, 0}, 0.7f);
    Vec3 w, f, b;
    for (int i = 0; i < 25; i++) {
        wrist_frame(r.shown[1], 1, w, f, b);
        r.sc.b.assign(1, Ball{w + f * 0.06f, 0.045f});
        r.frame();
    }
    char what[160];
    std::snprintf(what, sizeof what, "fingers: bent against the floor (middle %.2f from 0.70, push %.1f mm)",
                  r.shown[1].curl[2], r.ov.push_of(1).y * 1000);
    check(r.shown[1].curl[2] < 0.6f || r.ov.push_of(1).y > 0.005f, what);
    std::printf("  fingers: curls %.2f %.2f %.2f %.2f %.2f push %.1f mm\n", r.shown[1].curl[0], r.shown[1].curl[1], r.shown[1].curl[2], r.shown[1].curl[3], r.shown[1].curl[4], r.ov.push_of(1).y * 1000);
    check(std::fabs(r.shown[1].curl[2] - 0.7f) > 0.05f, "fingers: their curl changed by the surface");
    check(all_finite(r.shown[1]), "fingers: finite");

    // and the palm just over a table, open: they curl over it to rest on it (wrap)
    Run t;
    t.eye = eye_looking({0, 0, 0}, -0.7f);
    t.sc.s.push_back({{0, floor_y, 0}, {0, 1, 0}});
    t.tracked[1] = hand(1, {0.15f, floor_y + 0.016f, -0.40f}, {0, 0, -1}, {0, 1, 0}, 0.0f);
    for (int i = 0; i < 25; i++) {
        wrist_frame(t.shown[1], 1, w, f, b);
        t.sc.b.assign(1, Ball{w + f * 0.06f, 0.045f});
        t.frame();
    }
    std::snprintf(what, sizeof what, "fingers: finite and within 0..1 over a surface (middle %.2f)", t.shown[1].curl[2]);
    check(all_finite(t.shown[1]), what);
}

// Hands far from anything: nothing changes.
void test_free_air() {
    Run r;
    r.eye = eye_looking({0, 0, 0}, 0);
    r.sc.s.push_back({{0, 0, -3.0f}, {0, 0, 1}});
    r.tracked[0] = hand(0, {-0.15f, -0.1f, -0.35f}, {0, 1, 0}, {0, 0, 1}, 0.4f);
    r.tracked[1] = hand(1, {0.15f, -0.1f, -0.35f}, {0, 1, 0}, {0, 0, 1}, 0.4f);
    r.frames(8);
    for (int h = 0; h < 2; h++) {
        check(quest::length(r.shown[h].grip.position - r.tracked[h].grip.position) < 1e-5f, "free: as tracked");
        check(std::fabs(r.shown[h].curl[2] - 0.4f) < 1e-4f, "free: curls as given");
    }
    check(r.started[0] == 0 && r.started[1] == 0, "free: no tick");
}

// Bad input never makes a NaN.
void test_bad_input() {
    {
        Run r;
        r.eye = eye_looking({0, 0, 0}, 0);
        r.sc.s.push_back({{0, 0, -0.45f}, {0, 0, 1}});
        r.sc.nan = true;  // the depth reads as not a number
        r.tracked[1] = hand(1, {0.12f, -0.12f, -0.47f}, {0, 1, 0}, {0, 0, 1}, 0.2f);
        r.frames(6);
        check(all_finite(r.shown[1]), "nan depth: finite");
        check(r.ov.solids_at(1).n == 0, "nan depth: no surface");
        check(quest::length(r.shown[1].grip.position - r.tracked[1].grip.position) == 0.0f, "nan depth: as tracked");
    }
    {
        Run r;
        r.eye = eye_looking({0, 0, 0}, 0);
        r.sc.s.push_back({{0, 0, -0.45f}, {0, 0, 1}});
        r.tracked[1] = hand(1, {0.12f, -0.12f, -0.47f}, {0, 1, 0}, {0, 0, 1}, 0.2f);
        r.frames(6);
        // then a NaN controller and NaN curls
        HandInput bad = r.tracked[1];
        bad.grip.position.x = std::nanf("");
        r.tracked[1] = bad;
        r.frames(2);
        check(!std::isfinite(r.shown[1].grip.position.x) || all_finite(r.shown[1]), "nan grip: left alone");
        HandInput curls = hand(1, {0.12f, -0.12f, -0.47f}, {0, 1, 0}, {0, 0, 1}, 0.2f);
        curls.curl[1] = std::nanf("");
        curls.curl[3] = 7.0f;
        r.tracked[1] = curls;
        r.frames(4);
        check(all_finite(r.shown[1]), "nan curl: finite, within 0..1");
    }
    {
        Overlay ov;
        OverlayFrame f;
        f.hand[1] = hand(1, {0.12f, -0.12f, -0.47f}, {0, 1, 0}, {0, 0, 1}, 0.2f);
        fill_space(f.depth, eye_looking({0, 0, 0}, 0), false, false);
        f.depth.fov[2] = std::nanf("");
        float uv[Overlay::kProbeMax][2];
        ov.begin(f);
        check(ov.ask(0, f, uv) == 0, "nan fov: no probes");
        f.depth.fov[2] = 0.85f;
        f.depth.eye.position.y = std::nanf("");
        check(ov.ask(0, f, uv) == 0, "nan eye: no probes");
        ov.take(0, nullptr);
        ov.take(7, nullptr);
        HandInput h = f.hand[1];
        ov.touch_adjust(5, h);
        ov.touch_adjust(1, h);
        check(all_finite(h), "bad slots and hands: no harm");
    }
}

// The touch switched off: everything as tracked at once.
// 0.6.0: his posed limbs given (tasm2vr's overlay_body, from the IK): the guessed arms, trunk and legs step aside, and
// what lies inside a given limb is his, not the wall.
void test_given_body() {
    const float wall = -0.45f;
    int own[3] = {0, 0, 0};
    for (int k = 0; k < 3; k++) {
        Run r;
        r.eye = eye_looking({0, 0, 0}, 0);
        r.sc.s.push_back({{0, 0, wall}, {0, 0, 1}});
        r.tracked[1] = hand(1, {0.12f, -0.12f, wall + 0.013f - 0.05f}, {0, 1, 0}, {0, 0, 1}, 0.0f);
        if (k == 1) r.body.push_back(tvr::BodyCapsule{{1.5f, 0, 0}, {1.5f, -1, 0}, 0.1f});  // nothing of him near the hand
        if (k == 2) r.body.push_back(tvr::BodyCapsule{{0.24f, -0.25f, wall}, {0.24f, 0.10f, wall}, 0.04f});  // on the wall beside
        r.frames(12);
        own[k] = r.ov.own_points(1);
        check(all_finite(r.shown[1]), "given body: finite");
        check(r.ov.solids_at(1).n >= 1, "given body: the wall still found");
    }
    char what[200];
    std::snprintf(what, sizeof what, "given body: the guesses step aside (own points %d guessed, %d given far off)", own[0],
                  own[1]);
    check(own[1] < own[0], what);
    std::snprintf(what, sizeof what, "given body: a given limb's points are his (%d with it on the wall, %d without)", own[2],
                  own[1]);
    check(own[2] > own[1], what);
}

// 0.6.0: he runs at a wall (3 m/s, 72 frames a second: 4.2 cm a frame) with the palm out at it. The depth answers a
// frame late; with the room's place in the world given (first person), the surface kept is where the wall is NOW in
// the room, not where it was a frame ago. Without it (the control) the plane trails the wall by about a frame's run.
float carry_run(bool with_world, float* worst_out) {
    const float v = 3.0f / 72.0f;  // metres a frame
    const float wall0 = -0.66f;     // in the room at frame 0
    Run r;
    r.eye = eye_looking({0, 0, 0}, 0);
    r.tracked[1] = hand(1, {0.12f, -0.12f, -0.40f}, {0, 1, 0}, {0, 0, 1}, 0.0f);
    float worst = 0, last = 0;
    for (int i = 0; i < 4; i++) {
        // the room's origin moves -z through the world: world = 100 * room + t, t = 100 * (0, 0, -v i)
        tvr::WorldFromRoom w;
        w.valid = with_world;
        for (int k = 0; k < 9; k++) w.lin[k] = (k % 4 == 0) ? 100.0f : 0.0f;
        w.t[2] = -100.0f * v * static_cast<float>(i);
        w.scale = 100.0f;
        r.world = w;
        const float wall = wall0 + v * static_cast<float>(i);  // a still wall comes nearer in the room
        r.sc.s.assign(1, Surface{{0, 0, wall}, {0, 0, 1}});
        r.frame();
        const auto& so = r.ov.solids_at(1);
        if (i >= 2) {
            const float off = so.n >= 1 ? std::fabs(so.p[0].at.z - wall) : 1.0f;
            worst = std::max(worst, off);
            last = off;
        }
    }
    (void)last;
    if (worst_out) *worst_out = worst;
    return worst;
}

void test_carried_with_world() {
    float with = 0, without = 0;
    carry_run(true, &with);
    carry_run(false, &without);
    char what[200];
    std::snprintf(what, sizeof what, "carried: the wall kept where it is now, running at it (%.1f mm off; without the "
                  "world given %.1f mm)", with * 1000, without * 1000);
    check(with < 0.003f, what);
    check(without > 0.02f, "carried: the control trails the wall without the world given (the test sees the lag)");

    // a jump of the world (a cut, a teleport: 5 m in a frame) drops what was found, and the answer asked before it
    Run r;
    r.eye = eye_looking({0, 0, 0}, 0);
    r.tracked[1] = hand(1, {0.12f, -0.12f, -0.40f}, {0, 1, 0}, {0, 0, 1}, 0.0f);
    tvr::WorldFromRoom w;
    w.valid = true;
    for (int k = 0; k < 9; k++) w.lin[k] = (k % 4 == 0) ? 100.0f : 0.0f;
    w.scale = 100.0f;
    r.world = w;
    r.sc.s.assign(1, Surface{{0, 0, -0.55f}, {0, 0, 1}});
    r.frames(4);
    check(r.ov.solids_at(1).n >= 1, "carried: the wall found before the jump");
    r.world.t[0] = 500.0f;     // 5 m sideways in one frame
    r.sc.s.clear();            // nothing at the hand where he is now
    r.frame();
    char w2[160];
    std::snprintf(w2, sizeof w2, "carried: a jump of the world drops the surfaces (n %d, cuts %ld)",
                  r.ov.solids_at(1).n, r.ov.stats().cuts);
    check(r.ov.solids_at(1).n == 0 && r.ov.stats().cuts >= 1, w2);
    check(all_finite(r.shown[1]), "carried: finite");

    // a mirrored world (the game's axes a mirror of the room's) carries the same
    Run m;
    m.eye = eye_looking({0, 0, 0}, 0);
    m.tracked[1] = hand(1, {0.12f, -0.12f, -0.40f}, {0, 1, 0}, {0, 0, 1}, 0.0f);
    float worst = 0;
    const float v = 3.0f / 72.0f;
    for (int i = 0; i < 4; i++) {
        tvr::WorldFromRoom mw;
        mw.valid = true;
        mw.lin[0] = -100.0f, mw.lin[4] = 100.0f, mw.lin[8] = 100.0f;  // x mirrored
        mw.lin[1] = mw.lin[2] = mw.lin[3] = mw.lin[5] = mw.lin[6] = mw.lin[7] = 0;
        mw.t[2] = -100.0f * v * static_cast<float>(i);
        mw.scale = 100.0f;
        m.world = mw;
        const float wall = -0.66f + v * static_cast<float>(i);
        m.sc.s.assign(1, Surface{{0, 0, wall}, {0, 0, 1}});
        m.frame();
        if (i >= 2) {
            const auto& so = m.ov.solids_at(1);
            worst = std::max(worst, so.n >= 1 ? std::fabs(so.p[0].at.z - wall) : 1.0f);
        }
    }
    std::snprintf(what, sizeof what, "carried: a mirrored world carries it the same (%.1f mm off)", worst * 1000);
    check(worst < 0.003f, what);
}

// 0.6.0 (SH3 session 9's implied face): a table's edge seen from above, its front face hidden from the eyes, the floor
// 85 cm under the top. The palm lies on the top with the fingers out past the edge: the edge is found (its front face
// implied by the rays that went past it to the floor), the palm rests on the top, the fingers curl down over the edge
// and stop on its face instead of folding into the air.
void test_implied_edge(bool floor) {
    Run r;
    r.eye = eye_looking({0, 0, 0}, -0.7f);
    const float top = -0.45f, edge = -0.55f;
    Surface t{{0, top, 0}, {0, 1, 0}};
    t.limited = true, t.lim_at = {0, 0, edge}, t.lim_n = {0, 0, 1};  // the top this side of the edge
    r.sc.s = {t};
    if (floor) r.sc.s.push_back(Surface{{0, top - 0.85f, 0}, {0, 1, 0}});
    const float want = 0.15f;
    r.tracked[1] = hand(1, {0.10f, top + 0.016f, -0.44f}, {0, 0, -1}, {0, 1, 0}, want);
    Vec3 w, f, b;
    for (int i = 0; i < 25; i++) {
        wrist_frame(r.shown[1], 1, w, f, b);
        r.sc.b.assign(1, Ball{w + f * 0.05f, 0.04f});
        r.frame();
    }
    const auto& so = r.ov.solids_at(1);
    char what[220];
    std::snprintf(what, sizeof what, "implied edge (%s): an edge, its front face implied (n %d, convex %d, implied %d)",
                  floor ? "the floor below" : "nothing below", so.n, (int)so.convex, (int)so.implied);
    check(so.n == 2 && so.convex && so.implied, what);
    if (so.n == 2) {
        std::snprintf(what, sizeof what, "implied edge (%s): the top up (%.3f), the face out past the edge (%.3f %.3f %.3f "
                      "at z %.3f, the edge at %.3f)", floor ? "floor" : "nothing", so.p[0].n.y, so.p[1].n.x, so.p[1].n.y,
                      so.p[1].n.z, so.p[1].at.z, edge);
        check(so.p[0].n.y > 0.995f && so.p[1].n.z < -0.98f && std::fabs(so.p[1].at.z - edge) < 0.04f, what);
    }
    wrist_frame(r.shown[1], 1, w, f, b);
    const Vec3 face = w - b * 0.013f;
    const Vec3 push = r.ov.push_of(1);
    std::snprintf(what, sizeof what, "implied edge (%s): the palm rests on the top (%.1f mm), not pushed off the edge "
                  "(push %.1f %.1f %.1f mm)", floor ? "floor" : "nothing", (face.y - top) * 1000, push.x * 1000,
                  push.y * 1000, push.z * 1000);
    check(face.y - top > 0.002f && face.y - top < 0.04f && std::fabs(push.z) < 0.01f && std::fabs(push.x) < 0.01f, what);
    std::printf("  implied edge (%s): curls %.2f %.2f %.2f %.2f %.2f (asked %.2f)\n", floor ? "floor" : "nothing",
                r.shown[1].curl[0], r.shown[1].curl[1], r.shown[1].curl[2], r.shown[1].curl[3], r.shown[1].curl[4], want);
    std::snprintf(what, sizeof what, "implied edge (%s): the fingers curl down over the edge and stop on its face "
                  "(middle %.2f, asked %.2f)", floor ? "floor" : "nothing", r.shown[1].curl[2], want);
    check(r.shown[1].curl[2] > want + 0.08f && r.shown[1].curl[2] < want + 0.65f, what);
    check(all_finite(r.shown[1]), "implied edge: finite");
}

// A plain floor (no edge): no face is implied (the rays all stay on it).
void test_no_implied_on_floor() {
    Run r;
    r.eye = eye_looking({0, 0, 0}, -0.7f);
    r.sc.s.push_back({{0, -0.6f, 0}, {0, 1, 0}});
    r.tracked[1] = hand(1, {0.15f, -0.6f + 0.016f, -0.40f}, {0, 0, -1}, {0, 1, 0}, 0.1f);
    Vec3 w, f, b;
    for (int i = 0; i < 12; i++) {
        wrist_frame(r.shown[1], 1, w, f, b);
        r.sc.b.assign(1, Ball{w + f * 0.06f, 0.045f});
        r.frame();
    }
    char what[160];
    std::snprintf(what, sizeof what, "no edge: a plain floor stays one plane (n %d, implied %d)", r.ov.solids_at(1).n,
                  (int)r.ov.solids_at(1).implied);
    check(r.ov.solids_at(1).n == 1 && !r.ov.solids_at(1).implied, what);
}

void test_touch_off() {
    Run r;
    r.eye = eye_looking({0, 0, 0}, 0);
    const float wall = -0.45f;
    r.sc.s.push_back({{0, 0, wall}, {0, 0, 1}});
    r.tracked[1] = hand(1, {0.12f, -0.12f, wall - 0.03f}, {0, 1, 0}, {0, 0, 1}, 0.0f);
    r.frames(8);
    check(quest::length(r.ov.push_of(1)) > 0.01f, "off: pushed while on");
    r.touch = false;
    r.frames(8);
    check(r.ov.solids_at(1).n == 0, "off: no surface kept");
    check(quest::length(r.shown[1].grip.position - r.tracked[1].grip.position) < 1e-3f, "off: as tracked");
}

// 0.6.4: a web's shot looked along in the depth, as tasm2vr asks: the whole way, then finer between the two points a
// surface lies between; the answer the metres along the shot where it meets it.
tvr::RayAnswer shoot(Run& r, int h, Vec3 from, Vec3 dir, bool touch, int& asks) {
    const auto ask = [&](float lo, float range, int id) {
        OverlayFrame f;
        for (int k = 0; k < 2; k++) f.hand[k] = r.tracked[k];
        f.touch = touch;
        fill_space(f.depth, r.eye, r.space_flip_x, r.space_flip_y);
        f.web_ray[h].on = true;
        f.web_ray[h].id = id;
        f.web_ray[h].from = from;
        f.web_ray[h].dir = unit(dir);
        f.web_ray[h].lo = lo;
        f.web_ray[h].range = range;
        float uv[Overlay::kProbeMax][2], depth[Overlay::kProbeMax] = {};
        const int n = r.ov.ask(0, f, uv);
        for (int i = 0; i < n; i++) depth[i] = draw_depth(r.sc, f.depth, uv[i][0], uv[i][1]);
        r.ov.take(0, depth);
        asks++;
        tvr::RayAnswer a;
        int got = -1;
        check(r.ov.web_answer(h, got, a) && got == id, "web ray: its answer, by its number");
        check(!r.ov.web_answer(1 - h, got, a) && !r.ov.web_answer(h, got, a), "web ray: once, and that hand's only");
        return a;
    };
    const tvr::RayAnswer whole = ask(0, tvr::kWebReach, 7);
    if (!whole.hit) return whole;
    const tvr::RayAnswer fine = ask(whole.lo, whole.hi, 8);
    return fine.hit ? fine : whole;
}

void test_web_rays() {
    for (int flips = 0; flips < 4; flips++) {
        for (float wall : {-3.0f, -8.0f, -21.0f, -33.0f}) {
            for (int h = 0; h < 2; h++) {
                Run r;
                r.eye = eye_looking({0, 1.6f, 0}, 0.2f);
                r.sc.flip_x = r.space_flip_x = (flips & 1) != 0;
                r.sc.flip_y = r.space_flip_y = (flips & 2) != 0;
                r.sc.s.push_back({{0, 0, wall}, {0, 0, 1}});
                const Vec3 from{h == 0 ? -0.2f : 0.2f, 1.3f, -0.35f}, dir = unit({h == 0 ? -0.15f : 0.2f, 0.35f, -1.0f});
                r.sc.b.assign(1, Ball{from, 0.05f});  // his own hand, as the game drew it, at the shot's start
                int asks = 0;
                const tvr::RayAnswer a = shoot(r, h, from, dir, flips % 2 == 0, asks);
                const float want = (wall - from.z) / dir.z;
                char what[160];
                std::snprintf(what, sizeof what, "web ray: a wall %.0f m ahead (flips %d, hand %d): hit %d at %.2f, should be %.2f",
                              -wall, flips, h, a.hit, a.dist, want);
                check(a.hit && std::fabs(a.dist - want) < 0.03f * want + 0.05f, what);
            }
        }
    }
    int asks = 0;
    {
        Run r;  // the open sky: nothing met
        r.eye = eye_looking({0, 1.6f, 0}, 0.3f);
        const tvr::RayAnswer a = shoot(r, 1, {0.2f, 1.3f, -0.3f}, {0, 0.6f, -1}, false, asks);
        check(!a.hit && a.seen >= 4, "web ray: the sky is no hit");
    }
    {
        Run r;  // a lamp 3 m ahead hides some of the shot from the eye, far behind it: not what the web meets
        r.eye = eye_looking({0, 1.6f, 0}, 0.2f);
        r.sc.b.assign(1, Ball{{0, 2.49f, -3}, 0.05f});
        r.sc.s.push_back({{0, 0, -30}, {0, 0, 1}});
        const Vec3 from{0.2f, 1.3f, -0.3f};
        const Vec3 dir = unit({-0.02f, 0.33f, -1.0f});
        const tvr::RayAnswer a = shoot(r, 1, from, dir, false, asks);
        const float want = (-30 - from.z) / dir.z;
        char what[160];
        std::snprintf(what, sizeof what, "web ray: past something near that hides it: %.2f, should be %.2f (hit %d)", a.dist, want, a.hit);
        check(a.hit && std::fabs(a.dist - want) < 1.5f, what);
    }
    {
        Run r;  // shot behind him: none of it in the picture, and said so
        r.eye = eye_looking({0, 1.6f, 0}, 0);
        const tvr::RayAnswer a = shoot(r, 0, {-0.2f, 1.3f, 0.1f}, {0, 0.3f, 1}, false, asks);
        check(!a.hit && a.seen == 0, "web ray: behind him: not seen");
    }
    {
        // the touch's own answers are the same with a web's points before them
        Run plain, with;
        for (Run* r : {&plain, &with}) {
            r->eye = eye_looking({0, 0, 0}, 0);
            r->sc.s.push_back({{0, 0, -0.45f}, {0, 0, 1}});
            for (int h = 0; h < 2; h++)
                r->tracked[h] = hand(h, {h == 0 ? -0.12f : 0.12f, -0.12f, -0.48f}, {0, 1, 0}, {0, 0, 1}, 0.0f);
        }
        with.web = true;
        plain.frames(10);
        with.frames(10);
        for (int h = 0; h < 2; h++) {
            check(quest::length(plain.ov.push_of(h)) > 0.01f, "web ray and touch: touching");
            check(quest::length(plain.ov.push_of(h) - with.ov.push_of(h)) < 0.004f, "web ray and touch: the push the same");
        }
    }
}

}  // namespace

int main() {
    test_frame_math();
    test_no_depth();
    test_wall(false, false);
    test_wall(false, true);
    test_wall(true, true);
    test_wall_no_back();
    test_flip_matters();
    test_floor(false);
    test_floor(true);
    test_corner();
    test_poke();
    test_fingers_bend();
    test_free_air();
    test_bad_input();
    test_touch_off();
    test_given_body();
    test_carried_with_world();
    test_implied_edge(true);
    test_implied_edge(false);
    test_no_implied_on_floor();
    test_web_rays();
    std::printf("overlay_touch_test: %d passed, %d failed\n", g_pass, g_fail);
    if (g_fail == 0) std::printf("ALL PASS\n");
    return g_fail == 0 ? 0 : 1;
}
