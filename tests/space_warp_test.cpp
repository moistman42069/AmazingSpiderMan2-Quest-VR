// SPDX-License-Identifier: GPL-3.0-or-later
// The motion the headset makes its frames from (vr/space_warp_math.cpp) against places followed by hand.
#include <cmath>
#include <cstdio>
#include <random>

#include "vr/space_warp.h"

using namespace tvr;
using quest::Pose;
using quest::Quat;
using quest::Vec3;

namespace {
int g_bad = 0;
void check(bool ok, const char* what, double v = 0) {
    if (!ok) {
        g_bad++;
        if (g_bad < 30) std::printf("FAIL: %s (%g)\n", what, v);
    }
}
std::mt19937 rng(7);
float rnd(float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); }
Quat random_turn(float most) {
    Vec3 k{rnd(-1, 1), rnd(-1, 1), rnd(-1, 1)};
    const float l = quest::length(k);
    k = k * (1.0f / (l > 1e-3f ? l : 1.0f));
    const float a = rnd(-most, most) * 0.5f;
    return Quat{k.x * std::sin(a), k.y * std::sin(a), k.z * std::sin(a), std::cos(a)};
}
// The rig: the room in the world (a rotation, a place), units a metre
struct Rig {
    Quat turn;
    Vec3 at;
    float scale;
    Vec3 to_room(Vec3 w) const { return quest::rotate(quest::conjugate(turn), w - at) * (1.0f / scale); }
    Vec3 to_world(Vec3 r) const { return quest::rotate(turn, r * scale) + at; }
};
WarpView view_of(const Rig& rig, const Pose& head, const float axis[3], long frame, bool flip) {
    WarpView v;
    v.valid = true;
    v.frame = frame;
    v.kind = 1;
    v.scale = rig.scale;
    v.base = head;
    v.near_m = 0.04f;
    v.far_m = 5000;
    v.flipped = flip;
    for (int i = 0; i < 3; i++) v.axis[i] = axis[i];
    // world to base: room, then the head's inverse, then the axes' signs and units
    const Vec3 unit[4] = {{0, 0, 0}, {1000, 0, 0}, {0, 1000, 0}, {0, 0, 1000}};
    Vec3 q[4];
    for (int i = 0; i < 4; i++) {
        q[i] = quest::rotate(quest::conjugate(head.orientation), rig.to_room(unit[i]) - head.position) * rig.scale;
        q[i] = Vec3{q[i].x * axis[0], q[i].y * axis[1], q[i].z * axis[2]};
    }
    v.world_to_base = Mat4::identity();
    for (int c = 0; c < 3; c++) {
        const Vec3 d = (q[c + 1] - q[0]) * 0.001f;
        v.world_to_base.at(0, c) = d.x;
        v.world_to_base.at(1, c) = d.y;
        v.world_to_base.at(2, c) = d.z;
    }
    v.world_to_base.at(0, 3) = q[0].x;
    v.world_to_base.at(1, 3) = q[0].y;
    v.world_to_base.at(2, 3) = q[0].z;
    for (int e = 0; e < 2; e++) {
        Mat4 p{};
        const float n = 4, f = 500000, fw = -axis[2];  // looks along -z of tracking: axis z sign times -1
        p.at(0, 0) = 0.9f;
        p.at(0, 2) = 0.1f * (e ? 1 : -1);
        p.at(1, 1) = 0.85f;
        p.at(1, 2) = -0.12f;
        p.at(2, 2) = fw * (f + n) / (f - n);
        p.at(2, 3) = -2 * f * n / (f - n);
        p.at(3, 2) = fw;
        Mat4 shift = Mat4::identity();
        shift.at(0, 3) = (e ? -3.2f : 3.2f) * axis[0];
        v.base_to_clip[e] = p * shift;
    }
    return v;
}
void project(const Mat4& m, const float p[3], double out[4]) {
    for (int r = 0; r < 4; r++) {
        out[r] = double(m.at(r, 0)) * p[0] + double(m.at(r, 1)) * p[1] + double(m.at(r, 2)) * p[2] + m.at(r, 3);
    }
}
}  // namespace

int main() {
    const float kAxes[2][3] = {{1, 1, -1 * -1.0f}, {1, -1, -1}};  // GL's view, and the game's (y flipped, looks along +z)
    double worst = 0, worst_still = 0, worst_limb = 0;
    int cases = 0;
    for (int it = 0; it < 4000; it++) {
        const float* axis = kAxes[it % 2];
        const float scale = it % 3 ? 100.0f : 60.0f;
        Rig then{random_turn(3.0f), {rnd(-500, 500), rnd(-500, 500), rnd(-500, 500)}, scale};
        Rig now = then;
        const bool still = it % 5 == 0;
        if (!still) {
            now.turn = then.turn * random_turn(0.12f);
            now.at = then.at + Vec3{rnd(-1, 1), rnd(-1, 1), rnd(-1, 1)} * (scale * 0.8f);
        }
        const Pose head_then{{rnd(-.3f, .3f), rnd(1.2f, 1.8f), rnd(-.3f, .3f)}, random_turn(1.0f)};
        const Pose head_now{head_then.position + Vec3{rnd(-.02f, .02f), rnd(-.02f, .02f), rnd(-.02f, .02f)},
                            head_then.orientation * random_turn(0.10f)};
        WarpView a = view_of(then, head_then, axis, 10, axis[1] < 0), b = view_of(now, head_now, axis, 11, axis[1] < 0);
        const Pose anchor{{rnd(-2, 2), rnd(-.5f, .5f), rnd(-2, 2)}, random_turn(3.0f)};
        a.anchor_pose = b.anchor_pose = anchor;
        WarpBody ba, bb;
        ba.valid = bb.valid = true;
        ba.count = bb.count = 1;
        // a limb in the room: moves by itself there
        const Vec3 hand_then = head_then.position + quest::rotate(head_then.orientation, Vec3{0.1f, -0.2f, -0.5f});
        const Vec3 hand_now = hand_then + Vec3{rnd(-.1f, .1f), rnd(-.1f, .1f), rnd(-.1f, .1f)};
        const Vec3 along{0.05f, -0.1f, 0.2f};
        const auto put = [](const Rig& r, Vec3 p, float out[3]) {
            const Vec3 w = r.to_world(p);
            out[0] = w.x, out[1] = w.y, out[2] = w.z;
        };
        put(then, hand_then, ba.limb[0].a);
        put(then, hand_then + along, ba.limb[0].b);
        put(now, hand_now, bb.limb[0].a);
        put(now, hand_now + along, bb.limb[0].b);
        ba.limb[0].radius = bb.limb[0].radius = 0.08f * scale;
        const WarpMotion m = warp_motion(a, b, ba, bb);
        check(!m.cut, "a plain step is no cut", it);
        if (m.cut) continue;
        for (int k = 0; k < 12; k++) {
            // a place ahead of the head, 0.5 to 300 m
            const float dist = std::exp(rnd(std::log(0.5f), std::log(300.0f)));
            const Vec3 ray = quest::rotate(head_now.orientation, Vec3{rnd(-.7f, .7f), rnd(-.7f, .7f), -1});
            const Vec3 w = now.to_world(head_now.position + ray * dist);
            const float p[3] = {w.x, w.y, w.z};
            for (int e = 0; e < 2; e++) {
                double c[4], t[4];
                project(b.base_to_clip[e] * b.world_to_base, p, c);
                project(a.base_to_clip[e] * a.world_to_base, p, t);  // last frame's whole view (W1)
                if (c[3] < 30 || t[3] < 30) continue;  // (behind the eye, or at it)
                float ndc[4];
                for (int i = 0; i < 4; i++) ndc[i] = float(c[i] / c[3]);
                double r[4] = {};
                for (int i = 0; i < 4; i++) {
                    for (int j = 0; j < 4; j++) r[i] += double(m.back[e].at(i, j)) * ndc[j];
                }
                if (r[3] < 1e-9) continue;
                const double err = std::max(std::fabs(r[0] / r[3] - t[0] / t[3]), std::fabs(r[1] / r[3] - t[1] / t[3]));
                // (near things only: the depth's own precision at 300 m is the headset's problem as well)
                worst = std::max(worst, dist < 60 ? err : 0.0);
                cases++;
            }
        }
        // the limb: its end now plus its shift is where it was, in last frame's base space
        check(m.limbs == 1, "his limb is kept", it);
        float want[3];
        {
            const float* e = ba.limb[0].a;
            for (int r = 0; r < 3; r++) {
                want[r] = a.world_to_base.at(r, 0) * e[0] + a.world_to_base.at(r, 1) * e[1] + a.world_to_base.at(r, 2) * e[2] +
                          a.world_to_base.at(r, 3);
            }
        }
        for (int i = 0; i < 3; i++) worst_limb = std::max(worst_limb, double(std::fabs(m.limb_a[0][i] + m.limb_da[0][i] - want[i])));
        // W2: the room's movement: a place of the headset's space now, where last frame's room had that place of the world
        check(m.delta_valid, "the room's movement is given", it);
        for (int k = 0; k < 4 && m.delta_valid; k++) {
            const Vec3 s{rnd(-2, 2), rnd(0, 2), rnd(-2, 2)};
            const Vec3 r = quest::rotate(quest::conjugate(anchor.orientation), s - anchor.position);
            const Vec3 r_then = then.to_room(now.to_world(r));
            const Vec3 want_s = quest::rotate(anchor.orientation, r_then) + anchor.position;
            const Vec3 got = quest::rotate(m.delta.orientation, s) + m.delta.position;
            worst_still = std::max(worst_still, double(quest::length(got - want_s)));
        }
    }
    std::printf("%d places: worst %.5f of the half picture, rig still %.5f, limb %.4f units\n", cases, worst, worst_still, worst_limb);
    check(worst < 0.004, "a still place's motion", worst);
    check(worst_still < 0.002, "the room's movement (metres)", worst_still);
    check(worst_limb < 0.3, "a limb's motion (units)", worst_limb);
    // cuts
    const float* ax = kAxes[1];
    Rig r{random_turn(1), {0, 0, 0}, 100};
    const Pose h{{0, 1.6f, 0}, {0, 0, 0, 1}};
    WarpView a = view_of(r, h, ax, 5, true);
    Rig far = r;
    far.at = Vec3{900, 0, 0};
    WarpView b = view_of(far, h, ax, 6, true);
    check(warp_motion(a, b, {}, {}).cut, "a jump of 9 m is a cut");
    b = view_of(r, h, ax, 6, true);
    check(!warp_motion(a, b, {}, {}).cut, "standing still is no cut");
    b.frame = 8;
    check(warp_motion(a, b, {}, {}).cut, "a frame missing is a cut");
    b.frame = 6;
    b.kind = 2;
    check(warp_motion(a, b, {}, {}).cut, "another view is a cut");
    b.kind = 1;
    b.anchor = 3;
    check(warp_motion(a, b, {}, {}).cut, "a recentre is a cut");
    std::printf(g_bad == 0 ? "ALL PASS\n" : "%d FAILED\n", g_bad);
    return g_bad == 0 ? 0 : 1;
}
