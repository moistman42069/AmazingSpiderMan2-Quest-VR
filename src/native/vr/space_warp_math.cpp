// SPDX-License-Identifier: GPL-3.0-or-later
#include <cmath>

#include "vr/space_warp.h"

namespace tvr {
namespace {

constexpr float kJumpMetres = 4.0f;   // the world moved against the room by more in a frame: a cut (a dive at 60 m/s is
                                      // 1.7 m at 36 frames a second)
constexpr float kTurnCos = 0.906f;    // or turned by more than 25 degrees
constexpr float kLimbJump = 0.9f;     // a limb that moved further than this in a frame is taken as still

void apply(const Mat4& m, const float v[3], float out[3]) {
    for (int r = 0; r < 3; r++) out[r] = m.at(r, 0) * v[0] + m.at(r, 1) * v[1] + m.at(r, 2) * v[2] + m.at(r, 3);
}

// The room (the recentre's frame, metres) to a frame's base space (the game's view axes and units): the base head's
// inverse, then the axes' signs, then the units.
Mat4 room_to_base(const WarpView& v) {
    const quest::Quat qc = quest::conjugate(v.base.orientation);
    const quest::Vec3 unit[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    Mat4 m = Mat4::identity();
    for (int c = 0; c < 3; c++) {
        const quest::Vec3 col = quest::rotate(qc, unit[c]);
        const float cc[3] = {col.x, col.y, col.z};
        for (int r = 0; r < 3; r++) m.at(r, c) = v.axis[r] * cc[r] * v.scale;
    }
    const quest::Vec3 t = quest::rotate(qc, v.base.position);
    const float tt[3] = {t.x, t.y, t.z};
    for (int r = 0; r < 3; r++) m.at(r, 3) = -v.axis[r] * tt[r] * v.scale;
    return m;
}

Mat4 pose_matrix(const quest::Pose& p) {
    const quest::Vec3 unit[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    Mat4 m = Mat4::identity();
    for (int c = 0; c < 3; c++) {
        const quest::Vec3 col = quest::rotate(p.orientation, unit[c]);
        m.at(0, c) = col.x;
        m.at(1, c) = col.y;
        m.at(2, c) = col.z;
    }
    m.at(0, 3) = p.position.x;
    m.at(1, 3) = p.position.y;
    m.at(2, 3) = p.position.z;
    return m;
}

// A rigid 4x4 (rotation and place, metres) as a pose; false when it is not one (a mirror, a stretch).
bool matrix_pose(const Mat4& m, quest::Pose& out) {
    float r[3][3];
    for (int a = 0; a < 3; a++) {
        for (int b = 0; b < 3; b++) r[a][b] = m.at(a, b);
    }
    for (int c = 0; c < 3; c++) {
        const float l = std::sqrt(r[0][c] * r[0][c] + r[1][c] * r[1][c] + r[2][c] * r[2][c]);
        if (!(std::fabs(l - 1.0f) < 0.02f)) return false;
    }
    const float det = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) - r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
                      r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
    if (!(det > 0.95f)) return false;
    quest::Quat q;
    const float tr = r[0][0] + r[1][1] + r[2][2];
    if (tr > 0) {
        const float s = std::sqrt(tr + 1.0f) * 2.0f;
        q = {(r[2][1] - r[1][2]) / s, (r[0][2] - r[2][0]) / s, (r[1][0] - r[0][1]) / s, 0.25f * s};
    } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
        const float s = std::sqrt(1.0f + r[0][0] - r[1][1] - r[2][2]) * 2.0f;
        q = {0.25f * s, (r[0][1] + r[1][0]) / s, (r[0][2] + r[2][0]) / s, (r[2][1] - r[1][2]) / s};
    } else if (r[1][1] > r[2][2]) {
        const float s = std::sqrt(1.0f + r[1][1] - r[0][0] - r[2][2]) * 2.0f;
        q = {(r[0][1] + r[1][0]) / s, 0.25f * s, (r[1][2] + r[2][1]) / s, (r[0][2] - r[2][0]) / s};
    } else {
        const float s = std::sqrt(1.0f + r[2][2] - r[0][0] - r[1][1]) * 2.0f;
        q = {(r[0][2] + r[2][0]) / s, (r[1][2] + r[2][1]) / s, 0.25f * s, (r[1][0] - r[0][1]) / s};
    }
    const float ql = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!(ql > 0.5f) || !std::isfinite(ql)) return false;
    out.orientation = {q.x / ql, q.y / ql, q.z / ql, q.w / ql};
    out.position = {m.at(0, 3), m.at(1, 3), m.at(2, 3)};
    return std::isfinite(out.position.x) && std::isfinite(out.position.y) && std::isfinite(out.position.z);
}

}  // namespace

// 0.6.1 (session 19, W1 + W2): Meta's XrSpaceWarp sample gives each pixel's NDC now less its NDC through LAST frame's
// whole view-projection (the head's movement in it), and the app space's movement as appSpaceDeltaPose; the headset
// takes the head's and the space's parts back out itself from the depth. 0.6.0 left the head out and gave no space
// movement: every head turn and every metre run read as the world moving: smearing, judder.
WarpMotion warp_motion(const WarpView& then, const WarpView& now, const WarpBody& body_then, const WarpBody& body_now) {
    WarpMotion w;
    for (int e = 0; e < 2; e++) {
        w.back[e] = Mat4::identity();
        w.to_then[e] = Mat4::identity();
        w.clip_then[e] = now.base_to_clip[e];
        if (!invert(now.base_to_clip[e], w.to_base[e])) {
            w.to_base[e] = Mat4::identity();
            w.cut = true;
        }
    }
    if (!now.valid || !then.valid || then.frame != now.frame - 1 || then.kind != now.kind || then.anchor != now.anchor) {
        w.cut = true;
    }
    if (w.cut) return w;
    // A still place of the world, from this frame's base space to last frame's (both cameras whole: the head's turn,
    // the eyes' place, the player's running and swinging)
    Mat4 inv_now;
    if (!invert(now.world_to_base, inv_now)) {
        w.cut = true;
        return w;
    }
    const Mat4 x = then.world_to_base * inv_now;
    const float moved = std::sqrt(x.at(0, 3) * x.at(0, 3) + x.at(1, 3) * x.at(1, 3) + x.at(2, 3) * x.at(2, 3)) /
                        (now.scale > 0 ? now.scale : 1.0f);
    const float turn_cos = (x.at(0, 0) + x.at(1, 1) + x.at(2, 2) - 1.0f) * 0.5f;
    if (!std::isfinite(moved) || moved > kJumpMetres || !(turn_cos > kTurnCos)) {
        w.cut = true;
        return w;
    }
    for (int e = 0; e < 2; e++) {
        w.to_then[e] = x * w.to_base[e];
        w.clip_then[e] = then.base_to_clip[e];
        w.back[e] = then.base_to_clip[e] * w.to_then[e];
    }
    // the room's movement through the world: this frame's room to last frame's, in the headset's space
    Mat4 rb_then_inv;
    if (invert(room_to_base(then), rb_then_inv)) {
        const Mat4 in_room = rb_then_inv * x * room_to_base(now);
        Mat4 anchor_inv;
        const Mat4 anchor = pose_matrix(now.anchor_pose);
        if (invert(anchor, anchor_inv)) w.delta_valid = matrix_pose(anchor * in_room * anchor_inv, w.delta);
    }
    // his limbs: each end now and last frame, in last frame's base space (the shader finds the pixel there by to_then)
    if (body_then.valid && body_now.valid && body_then.count == body_now.count) {
        for (int i = 0; i < body_now.count && i < kWarpLimbs; i++) {
            const WarpLimb& n = body_now.limb[i];
            const WarpLimb& t = body_then.limb[i];
            if (!(n.radius > 0)) continue;
            float a[3], b[3], ta[3], tb[3], ca[3], cb[3];
            apply(then.world_to_base, n.a, a);
            apply(then.world_to_base, n.b, b);
            apply(then.world_to_base, t.a, ta);
            apply(then.world_to_base, t.b, tb);
            apply(now.world_to_base, n.a, ca);  // (now's camera: how far each end moved against the eyes)
            apply(now.world_to_base, n.b, cb);
            float ab2 = 0, da2 = 0, db2 = 0;
            bool fine = true;
            for (int k = 0; k < 3; k++) {
                ab2 += (b[k] - a[k]) * (b[k] - a[k]);
                da2 += (ta[k] - ca[k]) * (ta[k] - ca[k]);
                db2 += (tb[k] - cb[k]) * (tb[k] - cb[k]);
                fine = fine && std::isfinite(a[k]) && std::isfinite(b[k]) && std::isfinite(ta[k]) && std::isfinite(tb[k]);
            }
            if (!fine) continue;
            const float most = kLimbJump * now.scale;
            const bool still = da2 > most * most || db2 > most * most;  // (a limb that leapt against the eyes: as the world)
            const int j = w.limbs++;
            for (int k = 0; k < 3; k++) {
                w.limb_a[j][k] = a[k];
                w.limb_b[j][k] = b[k];
                w.limb_da[j][k] = still ? 0.0f : ta[k] - a[k];
                w.limb_db[j][k] = still ? 0.0f : tb[k] - b[k];
            }
            w.limb_a[j][3] = n.radius;
            w.limb_b[j][3] = ab2 > 1e-6f ? 1.0f / ab2 : 0.0f;
        }
    }
    return w;
}

}  // namespace tvr
