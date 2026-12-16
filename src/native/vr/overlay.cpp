// SPDX-License-Identifier: GPL-3.0-or-later
#include "vr/overlay.h"

#ifndef TVR_OVERLAY_NO_GL  // (tests/overlay_touch_test.cpp builds the touch's own work on the PC without GL)
#include <EGL/egl.h>
#include <GLES3/gl32.h>

#include "core/log.h"
#else
#define LOGI(...) ((void)0)
#define LOGE(...) ((void)0)
#endif

#include <algorithm>
#include <cmath>

namespace tvr {
namespace {

using quest::Pose;
using quest::Quat;
using quest::Vec3;
using Plane = Overlay::Plane;
using Solids = Overlay::Solids;

// ---- small math
float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross3(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Vec3 norm3(Vec3 a) {
    const float l = quest::length(a);
    return l > 1e-6f ? a * (1.0f / l) : Vec3{0, 0, 1};
}
Vec3 lerp3(Vec3 a, Vec3 b, float t) { return a + (b - a) * t; }
bool finite3(Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
bool finite_pose(const Pose& p) {
    const Quat& q = p.orientation;
    return finite3(p.position) && std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w) &&
           q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w > 0.25f;
}
// v turned about the unit axis `k` by `a` radians (Rodrigues)
Vec3 turn(Vec3 v, Vec3 k, float a) {
    const float c = std::cos(a), s = std::sin(a);
    return v * c + cross3(k, v) * s + k * (dot3(k, v) * (1 - c));
}

Mat4 pose_matrix(const Pose& p) {
    Mat4 m = Mat4::identity();
    const Vec3 x = quest::rotate(p.orientation, {1, 0, 0});
    const Vec3 y = quest::rotate(p.orientation, {0, 1, 0});
    const Vec3 z = quest::rotate(p.orientation, {0, 0, 1});
    const Vec3 cols[3] = {x, y, z};
    for (int c = 0; c < 3; c++) {
        m.at(0, c) = cols[c].x;
        m.at(1, c) = cols[c].y;
        m.at(2, c) = cols[c].z;
    }
    m.at(0, 3) = p.position.x;
    m.at(1, 3) = p.position.y;
    m.at(2, 3) = p.position.z;
    return m;
}

Mat4 view_matrix(const Pose& eye) {
    Mat4 m = pose_matrix(eye), inv;
    invert(m, inv);
    return inv;
}

// ---- the glove: the right hand in its own frame (metres): origin the knuckles' middle, +X the back of the hand,
// +Y toward the thumb, -Z the way the fingers point. The left is the right mirrored in its grip. (The phone's poke.)
struct Bone {
    Vec3 from, dir;
    float length, width, thick;
};

struct FingerDef {
    float y, z;            // knuckle
    float len[3];
    float width;
};
constexpr FingerDef kFingers[4] = {
    {0.026f, 0.000f, {0.044f, 0.026f, 0.022f}, 0.0185f},  // first
    {0.008f, -0.004f, {0.048f, 0.030f, 0.023f}, 0.0190f},  // middle
    {-0.010f, 0.000f, {0.045f, 0.028f, 0.022f}, 0.0180f},  // ring
    {-0.026f, 0.008f, {0.035f, 0.021f, 0.019f}, 0.0160f},  // little
};

// The hand's bones for the curls; tips[0..4] get the thumb's and the fingers' ends.
int hand_bones(const float curl[5], Bone* out, Vec3 tips[5]) {
    int n = 0;
    out[n++] = {{0.0f, 0.0f, 0.095f}, {0, 0, -1}, 0.105f, 0.085f, 0.030f};  // palm (from the wrist to the knuckles)
    out[n++] = {{0.0f, -0.002f, 0.155f}, {0, 0, -1}, 0.065f, 0.070f, 0.052f};  // cuff
    const Vec3 axis{0, 1, 0};
    for (int f = 0; f < 4; f++) {
        const FingerDef& d = kFingers[f];
        const float c = std::clamp(curl[f + 1], 0.0f, 1.0f);
        const float bend[3] = {c * 1.45f, c * 1.70f, c * 1.10f};  // knuckle, middle and end joints
        Vec3 p{0.0f, d.y, d.z};
        Vec3 dir{0, 0, -1};
        for (int s = 0; s < 3; s++) {
            dir = norm3(turn(Vec3{0, 0, -1}, axis, bend[0] + (s > 0 ? bend[1] : 0) + (s > 1 ? bend[2] : 0)));
            const float w = d.width * (1.0f - 0.08f * static_cast<float>(s));
            out[n++] = {p, dir, d.len[s], w, w * 0.92f};
            p = p + dir * d.len[s];
        }
        tips[f + 1] = p;
    }
    const float c = std::clamp(curl[0], 0.0f, 1.0f);
    Vec3 p{-0.010f, 0.034f, 0.055f};
    Vec3 dir = norm3(Vec3{-0.20f - 0.45f * c, 0.55f - 0.50f * c, -0.80f});
    const float len[3] = {0.040f, 0.032f, 0.026f};
    for (int s = 0; s < 3; s++) {
        const float w = 0.022f - 0.002f * static_cast<float>(s);
        out[n++] = {p, dir, len[s], w, w * 0.9f};
        p = p + dir * len[s];
        dir = norm3(dir + Vec3{-0.55f * c, -0.30f * c, 0.15f * c});
    }
    tips[0] = p;
    return n;
}

// The hand's frame in the grip. OpenXR's grip pose: its origin is the palm's centre (on the palm's surface) as it holds
// the handle; -Z runs through the curled fingers from the little finger to the thumb; +X is normal to the palm, into
// it for the right hand (so the back of the right hand is +X; the left is the mirror image), and +Y = Z x X, so the
// straight fingers point -Y. Back of the hand +X, thumb toward -Z, fingers -Y.
// The knuckles' middle (the first finger's knuckle line) sits 3.0 cm out toward the back of the hand and 4.6 cm on
// along the fingers from the palm's centre, as in SH3 Quest VR's hand (proven on the Quest over many tests: index
// knuckle 0.030, -0.046, -0.026 in the right grip). 0.3.0 had it at +2.6 cm toward the thumb's side instead (the hand
// sat 7 cm off, its wrist above the controller).
Mat4 hand_in_grip(bool left) {
    Mat4 m = Mat4::identity();
    // columns: X_h = X_g, Y_h = -Z_g, Z_h = Y_g
    m.at(0, 0) = 1;
    m.at(1, 0) = 0;
    m.at(2, 0) = 0;
    m.at(0, 1) = 0;
    m.at(1, 1) = 0;
    m.at(2, 1) = -1;
    m.at(0, 2) = 0;
    m.at(1, 2) = 1;
    m.at(2, 2) = 0;
    m.at(0, 3) = 0.030f;
    m.at(1, 3) = -0.046f;
    m.at(2, 3) = 0.000f;
    if (left) {  // mirrored across the grip's YZ plane
        Mat4 s = Mat4::identity();
        s.at(0, 0) = -1;
        m = s * m;
    }
    return m;
}

Vec3 apply(const Mat4& m, Vec3 v) {
    return {m.at(0, 0) * v.x + m.at(0, 1) * v.y + m.at(0, 2) * v.z + m.at(0, 3),
            m.at(1, 0) * v.x + m.at(1, 1) * v.y + m.at(1, 2) * v.z + m.at(1, 3),
            m.at(2, 0) * v.x + m.at(2, 1) * v.y + m.at(2, 2) * v.z + m.at(2, 3)};
}
Vec3 apply_dir(const Mat4& m, Vec3 v) {
    return {m.at(0, 0) * v.x + m.at(0, 1) * v.y + m.at(0, 2) * v.z, m.at(1, 0) * v.x + m.at(1, 1) * v.y + m.at(1, 2) * v.z,
            m.at(2, 0) * v.x + m.at(2, 1) * v.y + m.at(2, 2) * v.z};
}
Mat4 hand_base(const Pose& grip, bool left) { return pose_matrix(grip) * hand_in_grip(left); }

// 0.6.0: the room in the game's world (OverlayFrame::world): a room point to the world and back, and a point or a
// direction of the room as one map had it, in the room as another has it (the world held still between them).
Vec3 to_world(const WorldFromRoom& w, Vec3 p) {
    const float* l = w.lin;
    return {l[0] * p.x + l[1] * p.y + l[2] * p.z + w.t[0], l[3] * p.x + l[4] * p.y + l[5] * p.z + w.t[1],
            l[6] * p.x + l[7] * p.y + l[8] * p.z + w.t[2]};
}
Vec3 to_room(const WorldFromRoom& w, Vec3 q) {
    const float* l = w.lin;
    const Vec3 d{q.x - w.t[0], q.y - w.t[1], q.z - w.t[2]};
    const float s2 = w.scale * w.scale;
    return Vec3{l[0] * d.x + l[3] * d.y + l[6] * d.z, l[1] * d.x + l[4] * d.y + l[7] * d.z,
                l[2] * d.x + l[5] * d.y + l[8] * d.z} * (1.0f / s2);
}
Vec3 carried(const WorldFromRoom& from, const WorldFromRoom& to, Vec3 p) { return to_room(to, to_world(from, p)); }
Vec3 carried_dir(const WorldFromRoom& from, const WorldFromRoom& to, Vec3 v) {
    return carried(from, to, v) - carried(from, to, Vec3{0, 0, 0});
}
// How far the world carried the room point `at` from one map to the next (metres); `cut`: a jump no hand follows (over
// 1.5 m or 45 degrees in a frame: a recentre's leap, a cut, a teleport): what was found before it is dropped.
float world_moved(const WorldFromRoom& from, const WorldFromRoom& to, Vec3 at, bool& cut) {
    const float moved = quest::length(carried(from, to, at) - at);
    const Vec3 x = norm3(carried_dir(from, to, Vec3{1, 0, 0}));
    const Vec3 z = norm3(carried_dir(from, to, Vec3{0, 0, 1}));
    cut = !(moved < 1.5f) || !(x.x > 0.707f) || !(z.z > 0.707f);
    return moved;
}
bool world_ok(const WorldFromRoom& w) {
    if (!w.valid || !(std::isfinite(w.scale) && w.scale > 1e-3f)) return false;
    for (float v : w.lin)
        if (!std::isfinite(v)) return false;
    for (float v : w.t)
        if (!std::isfinite(v)) return false;
    return true;
}

// ---- his hand, for the touch: Spider-Man's right hand exactly as gl/skin_ik.cpp poses his (notes/swarm/session13/
// spiderman_skeleton.json: Bip001_R_Hand, each finger's three joints and its Nub as the tip), in the glove's frame:
// his wrist (hand) joint at (0, 0, 0.095) where skin_ik puts it (glove_frame's wrist), -Z from it to the middle
// finger's root (skin_ik's fingers' way), +X out of the back of the hand (skin_ik's back: the hand joint's -Y made
// square to that), +Y = back x fingers (the thumb's side). Thumb, first, middle, ring, little; root, middle joint, end
// joint, tip; each at curl 0: the four fingers straight, flat in the palm's plane; the thumb straight (skin_ik's fbind
// taken off) and its root turned level with the palm (skin_ik's thumb_flat). His left is the mirror image
// (hand_in_grip's). Metres at 100 game units a metre; the touch scales them about the wrist by 100 / the world's scale
// (as the IK draws him).
// Made by the ik agent's gen_overlay_hand.py (session 16) from the JSON with skin_ik's own math; tools/test_ik.py builds
// skin_ik_test against these tables, which checks them against skin_ik's posed fingers at several curls.
constexpr Vec3 kHis[5][4] = {
    {{-0.0149f, 0.0335f, 0.0545f}, {-0.0149f, 0.0503f, 0.0199f}, {-0.0149f, 0.0639f, -0.0080f}, {-0.0149f, 0.0739f, -0.0286f}},
    {{-0.0044f, 0.0264f, -0.0220f}, {-0.0044f, 0.0293f, -0.0481f}, {-0.0044f, 0.0323f, -0.0754f}, {-0.0044f, 0.0354f, -0.1026f}},
    {{0.0000f, 0.0000f, -0.0207f}, {0.0000f, -0.0023f, -0.0584f}, {0.0000f, -0.0041f, -0.0883f}, {0.0000f, -0.0056f, -0.1141f}},
    {{-0.0088f, -0.0239f, -0.0197f}, {-0.0088f, -0.0338f, -0.0493f}, {-0.0088f, -0.0422f, -0.0746f}, {-0.0088f, -0.0498f, -0.0976f}},
    {{-0.0200f, -0.0453f, -0.0053f}, {-0.0200f, -0.0611f, -0.0289f}, {-0.0200f, -0.0716f, -0.0445f}, {-0.0200f, -0.0843f, -0.0635f}},
};
// Each finger's hinge (all three of its joints turn about the one axis: the Biped's finger links bend about their
// own Z only), signed so a turn by + curls it toward the palm (the thumb across it).
constexpr Vec3 kHinge[5] = {
    {-0.9999f, 0.0107f, 0.0052f}, {-0.1175f, 0.9869f, 0.1104f}, {0.0717f, 0.9956f, -0.0598f},
    {0.2393f, 0.9214f, -0.3061f}, {0.3644f, 0.7736f, -0.5183f},
};
// The thumb's root turned back toward its rest by kThumbFlat * curl (0..1) about this axis (the hand's frame) through
// it: level with the palm open, as his bind has it (below the palm) in a fist (skin_ik's thumb_axis, thumb_flat).
constexpr Vec3 kThumbAxis{0.0000f, -0.8990f, -0.4379f};
constexpr float kThumbFlat = 0.3623f;
// Each joint's turn at curl 1 (a fist), radians: skin_ik.cpp's kCurlMax (degrees there). Keep in step.
constexpr float kBend[5][3] = {
    {0.2618f, 0.4363f, 0.6109f}, {1.2217f, 1.6581f, 1.2217f}, {1.3090f, 1.6581f, 1.2217f},
    {1.3090f, 1.6581f, 1.2217f}, {1.3090f, 1.5708f, 1.1345f},
};
constexpr Vec3 kWrist{0.0f, 0.0f, 0.095f};
constexpr float kPalmHalf = 0.013f;  // half his palm's thickness (metres at size 1)
constexpr float kBackMost = -0.2f;   // the most a finger is bent back: skin_ik's kCurlLeast (set_back_bend's floor)

Vec3 sized(Vec3 p, float size) { return kWrist + (p - kWrist) * size; }

// Finger f's root, middle joint, end joint and tip at curl c (the hand's frame), bent as skin_ik bends his: each joint
// k turns the joints past it about the finger's hinge through it by c * kBend[f][k]; c taken as skin_ik takes it
// (kBackMost..1, not finite: 0).
void finger_points(int f, float c, float size, Vec3 out[4]) {
    for (int j = 0; j < 4; j++) out[j] = sized(kHis[f][j], size);
    if (!std::isfinite(c)) c = 0;
    c = std::clamp(c, kBackMost, 1.0f);
    for (int k = 0; k < 3; k++) {
        const float a = c * kBend[f][k];
        for (int j = k + 1; j < 4; j++) out[j] = out[k] + turn(out[j] - out[k], kHinge[f], a);
    }
    if (f == 0) {
        const float a = -kThumbFlat * std::max(c, 0.0f);
        for (int j = 1; j < 4; j++) out[j] = out[0] + turn(out[j] - out[0], kThumbAxis, a);
    }
}

// The middle of his palm (the hand's frame): halfway from the wrist to the four fingers' roots' middle, on the palm's
// face.
Vec3 palm_middle(float size) {
    Vec3 k{0, 0, 0};
    for (int f = 1; f <= 4; f++) k = k + kHis[f][0] * 0.25f;
    return sized(kWrist + (k - kWrist) * 0.5f - Vec3{kPalmHalf, 0, 0}, size);
}

// His palm's skin (the hand's frame): at each finger's knuckle and the heel under it, on the palm's face and on the
// back of the hand, and the thumb's root: what rests on a surface.
int palm_points(float size, Vec3 out[10 + 8]) {
    const Vec3 face{kPalmHalf, 0, 0};
    int n = 0;
    for (int f = 1; f <= 4; f++) {
        const Vec3 k = kHis[f][0];
        const Vec3 heel = kWrist + (k - kWrist) * 0.35f;
        out[n++] = sized(k + face, size);
        out[n++] = sized(k - face, size);
        out[n++] = sized(heel + face, size);
        out[n++] = sized(heel - face, size);
    }
    out[n++] = sized(kHis[0][0] + face, size);
    out[n++] = sized(kHis[0][0] - face, size);
    return n;
}

// The shoulder of hand h (tracking): beside and below the eyes, turned with the head's yaw (SH3's).
Vec3 shoulder_of(const Pose& head, int h) {
    const Quat yaw = quest::yaw_quat(quest::tracking_yaw(head.orientation));
    return quest::level_eyes(head) + quest::rotate(yaw, Vec3{h == 0 ? -0.18f : 0.18f, -0.24f, 0.06f});
}

// His hand as drawn (tracking): the palm and each finger, skin radii; his forearm and upper arm guessed on to the
// shoulder (the elbow 45% of the way, dropped 8 cm).
int hand_capsules(const Pose& grip, bool left, const float curl[5], float size, bool arm, Vec3 shoulder,
                  BodyCapsule* out, int max) {
    const Mat4 base = hand_base(grip, left);
    int n = 0;
    const auto add = [&](Vec3 a, Vec3 b, float r) {
        if (n < max && finite3(a) && finite3(b)) out[n++] = BodyCapsule{a, b, r};
    };
    const auto at = [&](Vec3 p) { return apply(base, p); };
    add(at(kWrist), at(sized(kHis[1][0], size)), 0.022f * size);
    add(at(kWrist), at(sized(kHis[4][0], size)), 0.022f * size);
    add(at(kWrist), at(sized(kHis[0][0], size)), 0.018f * size);
    for (int f = 0; f < 5; f++) {
        Vec3 p[4];
        finger_points(f, curl[f], size, p);
        add(at(p[0]), at(p[1]), 0.012f * size);
        add(at(p[1]), at(p[3]), 0.011f * size);
    }
    if (arm) {
        const Vec3 w = at(kWrist);
        const Vec3 elbow = w + (shoulder - w) * 0.45f + Vec3{0, -0.08f, 0};
        add(w, elbow, 0.055f);
        add(elbow, shoulder, 0.065f);
    }
    return n;
}

constexpr float kOwnMargin = 0.012f;  // metres added to his body's parts (SH3's)
bool in_capsule(const BodyCapsule& c, Vec3 p) {
    const Vec3 ab = c.b - c.a;
    const float l2 = dot3(ab, ab);
    const float t = l2 > 1e-10f ? std::clamp(dot3(p - c.a, ab) / l2, 0.0f, 1.0f) : 0.0f;
    const Vec3 d = p - (c.a + ab * t);
    const float r = c.r + kOwnMargin;
    return dot3(d, d) < r * r;
}

// ---- the surfaces at each hand (SH3 Quest VR's sh3vr_body.cpp, session 8: Jak's and Ratchet's pose_arm planes from
// the depth). The surface the eye sees round the hand (the rings past the outline of his own hand, which hides the wall
// under it) is fitted with a plane, its farthest points dropped until the rest lie on it within kFitRms; what is left
// over makes a second plane when it lies on one (an edge: a table's top and front; or a corner: the floor and a wall).
// Kept a few frames (the probes answer a frame or two late), eased into the last fit when near it. A finger's point
// counts a plane only over its seen part (supported), so past a table's edge the fingers curl down over it.
constexpr int kRings = 3;
constexpr int kRingN[kRings] = {10, 14, 6};                // points on each ring
constexpr float kRingR[kRings] = {0.06f, 0.12f, 0.20f};   // their radii (metres, square to the eye's ray through the palm)
constexpr int kHandProbes = 1 + 10 + 14 + 6;
static_assert(2 * kHandProbes <= Overlay::kProbeMax, "two hands' probes");
constexpr float kNear = 0.40f;       // metres: a point farther than this from the palm is not at the hand
constexpr float kSupportMargin = 0.03f;
constexpr float kFitRms = 0.008f;    // metres: the points left on a plane lie this near it
constexpr float kFitOn = 0.015f;     // a point this near the first plane is on it (the rest may make a second)
constexpr int kPlaneKeep = 4;        // frames a plane is kept with no new answer
constexpr float kPalmGap = 0.004f;   // metres: his palm's skin kept this far off a surface
constexpr float kPushMost = 0.30f;   // a surface the palm would be moved farther than this out of is not the one at it
// The fingers (Jak's): out of a surface fast and on to one slower (a share of the way a frame: a probe that misses a
// frame never flicks them); the steps tried; how far past the controls' curl a finger over a surface the palm faces
// curls on to rest on it; how far a finger straightens to lie on a surface; half a finger's thickness.
constexpr float kFingerStops = 0.25f, kFingerFollows = 0.10f;
constexpr float kFingerFine = 0.02f, kFingerWrapMost = 0.70f, kFingerOpenMost = 0.80f, kFingerThick = 0.009f;
constexpr int kPushCurls = 6;

float side_of(const Plane& p, Vec3 q) { return dot3(p.n, q - p.at); }

// The plane through pts (least squares; its normal toward `eye`) and how near they lie (rms, metres); false for points
// along a line or bunched (under about 1.5 cm across).
bool fit_plane(const Vec3* pts, int n, Vec3 eye, Plane& out, float& rms) {
    if (n < 3) return false;
    Vec3 c{0, 0, 0};
    for (int i = 0; i < n; i++) c = c + pts[i];
    c = c * (1.0f / static_cast<float>(n));
    float xx = 0, xy = 0, xz = 0, yy = 0, yz = 0, zz = 0;
    for (int i = 0; i < n; i++) {
        const Vec3 r = pts[i] - c;
        xx += r.x * r.x, xy += r.x * r.y, xz += r.x * r.z;
        yy += r.y * r.y, yz += r.y * r.z, zz += r.z * r.z;
    }
    const float dx = yy * zz - yz * yz, dy = xx * zz - xz * xz, dz = xx * yy - xy * xy;
    const float most = std::max(dx, std::max(dy, dz));
    if (!(most > 5e-8f * static_cast<float>(n * n))) return false;
    Vec3 nn;
    if (most == dx) nn = {dx, xz * yz - xy * zz, xy * yz - xz * yy};
    else if (most == dy) nn = {xz * yz - xy * zz, dy, xy * xz - yz * xx};
    else nn = {xy * yz - xz * yy, xy * xz - yz * xx, dz};
    if (!finite3(nn) || quest::length(nn) < 1e-20f) return false;
    nn = norm3(nn);
    if (dot3(nn, eye - c) < 0) nn = nn * -1.0f;
    out = Plane{};
    out.at = c, out.n = nn;
    float e = 0;
    for (int i = 0; i < n; i++) {
        const float d = side_of(out, pts[i]);
        e += d * d;
    }
    rms = std::sqrt(e / static_cast<float>(n));
    return std::isfinite(rms) && finite3(c);
}

// The plane most of pts lie on: the farthest dropped one by one until the rest are within kFitRms (pts reordered, the
// ones kept first).
bool fit_most(Vec3* pts, int n, int least, Vec3 eye, Plane& out, float& rms, int& used) {
    while (n >= least) {
        if (!fit_plane(pts, n, eye, out, rms)) return false;
        if (rms <= kFitRms) {
            used = n;
            return true;
        }
        int worst = 0;
        float farthest = -1;
        for (int i = 0; i < n; i++) {
            const float d = std::fabs(side_of(out, pts[i]));
            if (d > farthest) farthest = d, worst = i;
        }
        std::swap(pts[worst], pts[n - 1]);
        n--;
    }
    return false;
}

// A plane's seen part: its first `used` points (fit_most keeps them first) and their middle.
void set_support(Plane& p, const Vec3* pts, int used) {
    p.nsup = 0;
    Vec3 m{0, 0, 0};
    for (int i = 0; i < used && p.nsup < Overlay::kSupportMost; i++) m = m + (p.sup[p.nsup++] = pts[i]);
    p.mid = p.nsup > 0 ? m * (1.0f / static_cast<float>(p.nsup)) : p.at;
}

// 0.6.0, SH3 Quest VR's session 9 (sh3vr_body.cpp implied_face): an edge seen from above (a table's top, its front face
// hidden from the eyes, so the fingers out past the edge lay flat in the air with nothing to curl down against). Where a
// probe's ray went past plane a to a surface well behind it (the floor) or to nothing, it crossed the plane where the
// plane is not (it would have been seen there). When every such crossing lies out one way from the points a was fitted
// to, and none among them (not a grating or the gaps between slats), a ends between the two: an edge, its front face
// square to a there (an implied plane: no points of its own, so counted everywhere; a itself over its points).
constexpr float kHoleBehind = 0.03f;  // metres: a ray's surface this far behind the plane went past it
constexpr int kHoleLeast = 3;         // crossings needed
bool implied_face(const Plane& a, const Vec3* pts, int n, const Vec3* beyond, int nb, Vec3 eye, Plane& out) {
    const float e = side_of(a, eye);
    if (a.nsup < 5 || e < 0.05f) return false;
    constexpr int kMost = 2 * Overlay::kProbeMax;
    Vec3 holes[kMost];
    int nh = 0;
    const auto add = [&](Vec3 q) {
        const float s = side_of(a, q);
        if (!(s < -kHoleBehind) || nh >= kMost) return;
        const Vec3 h = eye + (q - eye) * (e / (e - s));
        if (finite3(h)) holes[nh++] = h;
    };
    for (int i = 0; i < n; i++) add(pts[i]);
    for (int i = 0; i < nb; i++) add(beyond[i]);
    if (nh < kHoleLeast) return false;
    // the way out: the direction along a (from its seen part's middle) the most crossings share, each counted once: the
    // crossing with the most others within 45 degrees, then the mean of those within 60
    Vec3 dir[kMost];
    for (int i = 0; i < nh; i++) {
        Vec3 d = holes[i] - a.mid;
        d = d - a.n * dot3(d, a.n);
        const float len = quest::length(d);
        dir[i] = len > 1e-3f ? d * (1.0f / len) : Vec3{0, 0, 0};
    }
    int best = -1, best_n = 0;
    for (int i = 0; i < nh; i++) {
        int c = 0;
        for (int j = 0; j < nh; j++) c += dot3(dir[i], dir[j]) > 0.707f ? 1 : 0;
        if (c > best_n) best_n = c, best = i;
    }
    Vec3 u{0, 0, 0};
    if (best >= 0)
        for (int j = 0; j < nh; j++)
            if (dot3(dir[best], dir[j]) > 0.5f) u = u + dir[j];
    const float ulen = quest::length(u);
    if (best_n < kHoleLeast || !(ulen > 1e-3f)) return false;
    u = u * (1.0f / ulen);
    float reach = -1e9f, near = 1e9f;
    for (int i = 0; i < a.nsup; i++) reach = std::max(reach, dot3(a.sup[i] - a.mid, u));
    for (int i = 0; i < nh; i++)
        if (dot3(dir[i], u) > 0.5f) near = std::min(near, dot3(holes[i] - a.mid, u));
    if (near < reach - 0.01f) return false;  // a crossing among the points: a gap, not an end
    const float edge = std::min((reach + near) * 0.5f, reach + 0.03f);
    out = Plane{};
    out.at = out.mid = a.mid + u * edge;
    out.n = u;
    return finite3(out.at) && finite3(out.n);
}

// The planes from one hand's points (tracking); `beyond`: where its rays went past the hand (to a surface out of its
// reach, or to nothing: far along the ray), for an edge's implied face.
bool fit_solids(Vec3* pts, int n, const Vec3* beyond, int nb, Vec3 eye, Solids& out) {
    out = Solids{};
    Plane a;
    float rms = 0;
    int used = 0;
    if (!fit_most(pts, n, 5, eye, a, rms, used)) return false;
    set_support(a, pts, used);
    out.p[0] = a, out.n = 1, out.rms = rms, out.points = used;
    Vec3 rest[Overlay::kProbeMax];
    int m = 0;
    for (int i = 0; i < n && m < Overlay::kProbeMax; i++)
        if (std::fabs(side_of(a, pts[i])) > kFitOn) rest[m++] = pts[i];
    Plane b;
    if (m >= 4 && fit_most(rest, m, 4, eye, b, rms, used) && dot3(a.n, b.n) < 0.87f) {
        set_support(b, rest, used);
        // An edge when each face lies behind the other's plane (a table's top and front), a corner when in front.
        const float ab = side_of(a, b.mid), ba = side_of(b, a.mid);
        if ((ab < -0.01f && ba < -0.01f) || (ab > 0.01f && ba > 0.01f)) {
            out.p[1] = b, out.n = 2, out.convex = ab < 0;
            out.points += used;
        }
    }
    if (out.n == 1) {
        Plane face;
        if (implied_face(out.p[0], pts, n, beyond, nb, eye, face)) {
            out.p[1] = face;
            out.n = 2;
            out.convex = out.implied = true;
        }
    }
    return true;
}

// Whether q lies over the part of plane p the depth showed: along the plane, no farther from its points' middle than
// the farthest of them that way, and kSupportMargin.
bool supported(const Plane& p, Vec3 q) {
    if (p.nsup < 3) return true;
    Vec3 u = q - p.mid;
    u = u - p.n * dot3(u, p.n);
    const float len = quest::length(u);
    if (len < 1e-4f) return true;
    u = u * (1.0f / len);
    float reach = 0;
    for (int i = 0; i < p.nsup; i++) reach = std::max(reach, dot3(p.sup[i] - p.mid, u));
    return len <= reach + kSupportMargin;
}

int solid_count(const Solids& so) { return so.convex ? 1 : so.n; }
// How far q is in front of solid k's surface (metres; below 0 in it): an edge's solid is behind both its planes.
float solid_clear(const Solids& so, int k, Vec3 q) {
    return so.convex ? std::max(side_of(so.p[0], q), side_of(so.p[1], q)) : side_of(so.p[k], q);
}
// The same for a finger's point, each plane counted only over its seen part (supported): past a table's edge, out of
// its top's reach, a finger is free to curl down.
float finger_clear(const Solids& so, int k, Vec3 q) {
    if (!so.convex) return supported(so.p[k], q) ? side_of(so.p[k], q) : 1.0f;
    // An edge whose front face is implied (SH3 session 9) is the whole wedge, under its top and behind its face, within
    // 15 cm of the edge or over the top's seen part (SH3's vr133: judged by the implied face alone past the top's seen
    // part, fingers lying on the seat counted as in it and lifted the palm 49 mm off it).
    if (so.implied) {
        const float a = side_of(so.p[0], q), b = side_of(so.p[1], q);
        return supported(so.p[0], q) || b > -0.15f ? std::max(a, b) : 1.0f;
    }
    float c = -1e9f;
    bool any = false;
    for (int i = 0; i < 2; i++)
        if (supported(so.p[i], q)) c = std::max(c, side_of(so.p[i], q)), any = true;
    return any ? c : 1.0f;
}

// How far the hand (its frame `base`, tracking) moves to rest on the surfaces `so` instead of in them: out along their
// normals (a hand pressed on a wall slides along it with the controller). A surface the shoulder is behind is not one
// the arm went through; an edge moves the hand out of the face it needs least (kept while near: `face`). What rests on
// it: the palm, and each finger at the curl, from the controls' to straightened by up to kFingerOpenMost, that keeps
// it out of the surface best (Alyx's hand, SH3's vr124/vr125): a hand poked at a wall stops at its fingertips; laid flat
// on it, its palm rests there with the fingers flat; a fist stops at its knuckles. `clear_out`: how near it is.
Vec3 palm_push(const Solids& so, const Mat4& base, const float want[5], float size, float back, bool use_shoulder,
               Vec3 sh, int& face, float* clear_out) {
    Vec3 pts[18];
    const int n = palm_points(size, pts);
    for (int i = 0; i < n; i++) pts[i] = apply(base, pts[i]);
    Vec3 root[5], fp[5][kPushCurls][3];
    for (int f = 0; f < 5; f++) {
        const float w = std::clamp(want[f], back, 1.0f);
        const float lo = std::max(back, w - kFingerOpenMost);
        for (int c = 0; c < kPushCurls; c++) {
            Vec3 p[4];
            finger_points(f, w + (lo - w) * static_cast<float>(c) / (kPushCurls - 1), size, p);
            root[f] = apply(base, p[0]);
            for (int j = 0; j < 3; j++) fp[f][c][j] = apply(base, p[j + 1]);
        }
    }
    const float finger_gap = kFingerThick * size + 0.002f;  // a finger's skin kept 2 mm off it
    Vec3 push{0, 0, 0};
    for (int pass = 0; pass < 2; pass++)
        for (int k = 0; k < solid_count(so); k++) {
            if (use_shoulder && solid_clear(so, k, sh) < 0) continue;
            if (so.convex) {
                float need[2] = {0, 0};
                bool in = false;
                for (int i = 0; i < n; i++) {
                    const Vec3 q = pts[i] + push;
                    const float a = side_of(so.p[0], q), b = side_of(so.p[1], q);
                    if (a < kPalmGap && b < kPalmGap) {
                        in = true;
                        need[0] = std::max(need[0], kPalmGap - a), need[1] = std::max(need[1], kPalmGap - b);
                    }
                }
                for (int f = 0; f < 5; f++) {
                    if (solid_clear(so, k, root[f] + push) < 0) continue;
                    float best[2] = {1e9f, 1e9f};  // the least move out of each face that frees it at some curl
                    for (int c = 0; c < kPushCurls; c++) {
                        float nc = 0;
                        for (int j = 0; j < 3; j++) {
                            const float cl = finger_clear(so, 0, fp[f][c][j] + push);
                            if (cl < finger_gap) nc = std::max(nc, finger_gap - cl);
                        }
                        best[0] = std::min(best[0], nc), best[1] = std::min(best[1], nc);
                    }
                    if (best[0] > 0 && best[1] > 0) {
                        in = true;
                        need[0] = std::max(need[0], best[0]), need[1] = std::max(need[1], best[1]);
                    }
                }
                if (!in) continue;
                int j = face & 1;
                if (need[1 - j] + 0.03f < need[j]) j = 1 - j;
                face = j;
                if (need[j] < kPushMost) push = push + so.p[j].n * need[j];
            } else {
                float need = 0;
                for (int i = 0; i < n; i++) need = std::max(need, kPalmGap - side_of(so.p[k], pts[i] + push));
                for (int f = 0; f < 5; f++) {
                    if (side_of(so.p[k], root[f] + push) < 0) continue;
                    float best = 1e9f;
                    for (int c = 0; c < kPushCurls; c++) {
                        float nc = 0;
                        for (int j = 0; j < 3; j++) nc = std::max(nc, finger_gap - finger_clear(so, k, fp[f][c][j] + push));
                        best = std::min(best, nc);
                    }
                    need = std::max(need, best);
                }
                if (need > 0 && need < kPushMost) push = push + so.p[k].n * need;
            }
        }
    if (clear_out) {
        float least = 1.0f;
        for (int k = 0; k < solid_count(so); k++)
            for (int i = 0; i < n; i++) least = std::min(least, solid_clear(so, k, pts[i] + push));
        *clear_out = least;
    }
    return push;
}

// Whether finger f at curl c, the hand's frame `base`, meets a surface of `so`: its joints and tip within kFingerThick
// of one its knuckle is in front of, each plane where it was seen.
bool finger_meets(int f, float c, const Mat4& base, const Solids& so, float size) {
    Vec3 p[4];
    finger_points(f, c, size, p);
    const Vec3 root = apply(base, p[0]);
    for (int k = 0; k < solid_count(so); k++) {
        if (solid_clear(so, k, root) < 0) continue;
        for (int j = 1; j < 4; j++)
            if (finger_clear(so, k, apply(base, p[j])) < kFingerThick * size) return true;
    }
    return false;
}

// Finger f against the surfaces it is at (Jak's and Ratchet's touch_fingers; SH3's world_finger): from the curl it is
// drawn at toward the one the controls ask (`want`), stopped where it meets a surface; over a surface the palm faces
// (`wrap`) it curls on until it rests on it (kFingerWrapMost at most); found in one (the hand moved), the nearest free
// curl either way. `off` is the finger's own state (its curl off the controls'), eased: out of a surface at
// kFingerStops, on to one at kFingerFollows. Returns the curl to draw (0..1).
float world_finger(int f, float want, float& off, const Mat4& base, const Solids& so, bool wrap, float size, float back,
                   bool& met) {
    if (!std::isfinite(off)) off = 0;
    const float cur = std::clamp(want + off, back, 1.0f);
    float goal = want;
    bool in_it = false;
    float to = cur;
    met = false;
    if (so.n > 0) {
        if (wrap) {
            const float top = std::min(want + kFingerWrapMost, 1.0f);
            for (float c = want + kFingerFine; c <= top + 1e-3f; c += kFingerFine)
                if (finger_meets(f, c, base, so, size)) {
                    goal = std::max(goal, c - kFingerFine);
                    met = true;
                    break;
                }
        }
        in_it = finger_meets(f, cur, base, so, size);
        if (in_it) {
            met = true;
            const float first = goal >= cur ? 1.0f : -1.0f;
            bool found = false;
            for (int step = 1; step <= 50 && !found; step++) {
                const float d = kFingerFine * static_cast<float>(step);
                const float tries[2] = {cur + first * d, cur - first * d};
                for (float c : tries)
                    if (!found && c >= back && c <= 1.0f && !finger_meets(f, c, base, so, size)) {
                        to = c;
                        found = true;
                    }
            }
        } else {
            const float way = goal >= cur ? 1.0f : -1.0f;
            for (int step = 0; step < 50 && to != goal; step++) {
                const float next = std::fabs(goal - to) <= kFingerFine ? goal : to + way * kFingerFine;
                if (finger_meets(f, next, base, so, size)) {
                    met = true;
                    break;
                }
                to = next;
            }
        }
    } else {
        to = goal;
    }
    const float wanted = to - want;
    const float rate = in_it || wanted < off ? kFingerStops : kFingerFollows;
    off += (wanted - off) * rate;
    if (std::fabs(off) < 1e-4f) off = 0;
    const float out = std::clamp(want + off, back, 1.0f);
    return std::isfinite(out) ? out : std::clamp(want, 0.0f, 1.0f);
}

// The eye-space distance (metres, along the view) a window depth of the game's stands for.
float depth_to_distance(const DepthSpace& s, float d) {
    const float ndc = d * 2.0f - 1.0f;
    const float den = ndc * s.p32 - s.p22;
    if (std::fabs(den) < 1e-9f) return 1e9f;
    const float vz = (s.p23 - ndc * s.p33) / den;
    return s.forward * vz / s.scale;
}

#ifndef TVR_OVERLAY_NO_GL
// ---- GL
GLuint compile(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = {};
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        LOGE("overlay: a shader did not compile: %s", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

GLuint link(const char* vs, const char* fs) {
    GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs);
    if (v == 0 || f == 0) return 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "a_pos");
    glBindAttribLocation(p, 1, "a_nrm");
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        LOGE("overlay: a program did not link");
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

const char* kQuadVs = R"(#version 300 es
out vec2 v_uv;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    v_uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

const char* kVignetteFs = R"(#version 300 es
precision mediump float;
in vec2 v_uv;
uniform float u_amount;
uniform float u_blink;
out vec4 o;
void main() {
    vec2 d = (v_uv - 0.5) * 2.0;
    float r = length(d);
    float inner = mix(1.25, 0.45, u_amount);
    float a = smoothstep(inner, inner + 0.35, r) * step(0.001, u_amount);
    o = vec4(0.0, 0.0, 0.0, max(a, u_blink));
}
)";

// His web: three threads wound round each other, white, a little shaded where one passes under another; hidden where the
// scene's depth of this eye is nearer. Far off the threads are finer than a pixel: one even line.
const char* kWebVs = R"(#version 300 es
layout(location = 0) in vec4 a_clip;
layout(location = 1) in vec4 a_more;
out vec4 v_more;
void main() {
    v_more = a_more;
    gl_Position = a_clip;
}
)";
const char* kWebFs = R"(#version 300 es
precision highp float;
uniform highp sampler2D u_depth;
uniform vec4 u_rows;    // p22, p23, p32, p33
uniform vec4 u_view;    // forward, scale, 1 / width, 1 / height
uniform int u_hide;
uniform vec2 u_turn;    // 1: the depth copy lies the other way round in x, y (DepthSpace: the eye's picture is upright)
in vec4 v_more;         // metres ahead, across, metres along, how solid
out vec4 o;
void main() {
    if (u_hide != 0) {
        vec2 uv = gl_FragCoord.xy * u_view.zw;
        uv = mix(uv, 1.0 - uv, u_turn);
        float ndc = textureLod(u_depth, uv, 0.0).r * 2.0 - 1.0;
        float den = ndc * u_rows.z - u_rows.x;
        if (abs(den) > 1e-9) {
            float far = u_view.x * (u_rows.y - ndc * u_rows.w) / den / u_view.y;
            if (far > 0.0 && v_more.x > far + 0.03 + 0.01 * far) discard;
        }
    }
    float turn = v_more.z * 95.0;
    float fine = clamp(fwidth(turn) * 0.8, 0.0, 1.0);
    float lit = 0.0, solid = 0.0;
    for (int i = 0; i < 3; i++) {
        float a = turn + float(i) * 2.0944;
        float d = abs(v_more.y - 0.52 * sin(a));
        float s = smoothstep(0.46, 0.26, d);
        lit = max(lit, s * (0.80 + 0.20 * cos(a)));
        solid = max(solid, s);
    }
    lit = mix(lit, 0.95, fine);
    solid = mix(solid, smoothstep(1.0, 0.55, abs(v_more.y)), fine);
    o = vec4(vec3(lit) * vec3(0.97, 0.98, 1.0), solid * v_more.w);
}
)";

// Each output pixel: the game's depth at one probe's place, in three bytes (64 probes: Overlay::kProbeMax).
const char* kProbeFs = R"(#version 300 es
precision highp float;
uniform highp sampler2D u_depth;
uniform vec2 u_uv[64];
uniform int u_count;
out vec4 o;
void main() {
    int i = int(gl_FragCoord.x);
    if (i >= u_count) { o = vec4(1.0); return; }
    float d = texture(u_depth, u_uv[i]).r;
    d = clamp(d, 0.0, 0.9999999);
    vec3 e = fract(d * vec3(1.0, 255.0, 65025.0));
    e -= e.yzz * vec3(1.0 / 255.0, 1.0 / 255.0, 0.0);
    o = vec4(e, 1.0);
}
)";
static_assert(Overlay::kProbeMax == 64, "kProbeFs's u_uv");

GLint uloc(GLuint p, const char* n) { return glGetUniformLocation(p, n); }
#endif

}  // namespace

quest::Vec3 index_tip(const Pose& grip, bool left, float curl, float size) {
    // 0.6.0: his own first finger's tip as gl/skin_ik draws it (the generic glove's was about 1 cm short of it)
    if (!std::isfinite(curl)) curl = 0;
    if (!(std::isfinite(size) && size > 0.1f)) size = 1.0f;
    Vec3 p[4];
    finger_points(1, std::clamp(curl, 0.0f, 1.0f), size, p);
    return apply(hand_base(grip, left), p[3]);
}

void glove_frame(const Pose& grip, bool left, Vec3& wrist, Vec3& fingers, Vec3& back) {
    const Mat4 base = pose_matrix(grip) * hand_in_grip(left);
    wrist = apply(base, kWrist);
    const Vec3 o = apply(base, Vec3{0, 0, 0});
    fingers = norm3(apply(base, Vec3{0, 0, -1}) - o);
    back = norm3(apply(base, Vec3{1, 0, 0}) - o);
}

// ---- the touch's work (no GL)

OverlayTouch Overlay::begin(const OverlayFrame& frame) {
    OverlayTouch t;
    m_serial++;
    const DepthSpace& d = frame.depth;
    m_on = frame.touch && d.valid;
    if (d.valid && finite_pose(d.eye)) {
        m_head = d.eye;
        m_head_valid = true;
        if (std::isfinite(d.scale) && d.scale > 1e-3f) m_size = std::clamp(100.0f / d.scale, 0.5f, 2.0f);
    }
    // 0.6.0: the kept surfaces carried with the world (his body moved it past the room since the last begin); a jump
    // (a recentre, a cut, a snap turn: over 1.5 m or 45 degrees in a frame) drops them, the next answer finds them again
    if (world_ok(frame.world) && world_ok(m_world)) {
        const Vec3 at = m_head_valid ? m_head.position : Vec3{0, 0, 0};
        bool cut = false;
        const float moved = world_moved(m_world, frame.world, at, cut);
        if (moved > 1e-5f || cut || norm3(carried_dir(m_world, frame.world, Vec3{1, 0, 0})).x < 0.99999f) {
            if (cut) m_stats.cuts++;
            else m_stats.carried++, m_stats.carried_most = std::max(m_stats.carried_most, moved);
            for (int h = 0; h < 2; h++) {
                Solids& so = m_kept[h].s;
                if (so.n == 0) continue;
                if (cut) {
                    m_kept[h] = Kept{};
                    continue;
                }
                for (int i = 0; i < so.n; i++) {
                    Plane& p = so.p[i];
                    p.at = carried(m_world, frame.world, p.at);
                    p.mid = carried(m_world, frame.world, p.mid);
                    p.n = norm3(carried_dir(m_world, frame.world, p.n));
                    for (int k = 0; k < p.nsup; k++) p.sup[k] = carried(m_world, frame.world, p.sup[k]);
                }
            }
        }
    }
    m_world = world_ok(frame.world) ? frame.world : WorldFromRoom{};
    m_stats.body_given = frame.body_count;
    for (int h = 0; h < 2; h++) {
        if (m_kept[h].age < 1000) m_kept[h].age++;
        if (!m_on) m_kept[h] = Kept{};
        t.touching[h] = m_on && m_contact[h];
        t.started[h] = t.touching[h] && !m_told[h];
        m_told[h] = t.touching[h];
    }
    return t;
}

int Overlay::ask(int slot, const OverlayFrame& frame, float uv[][2]) {
    if (slot < 0 || slot >= kSets) return 0;
    ProbeSet& s = m_sets[slot];
    s.n = s.web_n = 0;
    s.ncaps = 0;
    s.hand_asked[0] = s.hand_asked[1] = s.web_asked[0] = s.web_asked[1] = false;
    const DepthSpace& d = frame.depth;
    const bool webs = frame.web_ray[0].on || frame.web_ray[1].on;
    if ((!frame.touch && !webs) || !d.valid || !finite_pose(d.eye)) return 0;
    for (float v : d.fov)
        if (!std::isfinite(v) || std::fabs(v) > 1.55f) return 0;
    const float tl = std::tan(d.fov[0]), tr = std::tan(d.fov[1]), tu = std::tan(d.fov[2]), td = std::tan(d.fov[3]);
    if (!(tr - tl > 1e-3f) || !(tu - td > 1e-3f)) return 0;
    s.space = d;
    s.world = world_ok(frame.world) ? frame.world : WorldFromRoom{};
    const Mat4 view = view_matrix(d.eye);
    const Vec3 up = quest::rotate(d.eye.orientation, Vec3{0, 1, 0});
    // 0.6.4: points along a web just shot, where the picture has them (the far ones farther apart)
    for (int h = 0; h < 2; h++) {
        const OverlayFrame::WebRay& r = frame.web_ray[h];
        if (!r.on || !finite3(r.from) || !finite3(r.dir) || !(r.range > r.lo)) continue;
        for (int i = 0; i < kWebProbes && s.web_n < kProbeMax; i++) {
            const float k = static_cast<float>(i) / (kWebProbes - 1);
            const float t = r.lo > 0 ? r.lo + (r.range - r.lo) * k : kWebNearest * std::pow(r.range / kWebNearest, k);
            const Vec3 e = apply(view, r.from + r.dir * t);
            const float dist = -e.z;
            if (!(dist > 0.05f)) continue;
            const float x = e.x / dist, y = e.y / dist;
            const float u = (x - tl) / (tr - tl), v = (y - td) / (tu - td);
            if (!(u >= 0 && u <= 1 && v >= 0 && v <= 1)) continue;
            uv[s.web_n][0] = d.flip_x ? 1.0f - u : u;
            uv[s.web_n][1] = d.flip_y ? 1.0f - v : v;
            WebProbe& p = s.w[s.web_n++];
            p.hand = h;
            p.t = t;
            p.eye_dist = dist;
        }
        s.web_asked[h] = true;
        s.web_id[h] = r.id;
    }
    if (!frame.touch) return s.web_n;
    // his own body: what the frame gives (0.6.0: his posed arms, legs and trunk from the IK), his hands as drawn; his
    // arms, trunk and legs only guessed (from the eyes) when the frame gives none
    int given = 0;
    for (int i = 0; i < frame.body_count && i < kBodyCapsuleMax && s.ncaps < kCapsMax; i++) {
        const BodyCapsule& c = frame.body[i];
        if (finite3(c.a) && finite3(c.b) && std::isfinite(c.r) && c.r >= 0 && c.r < 1.0f) {
            s.caps[s.ncaps++] = c;
            given++;
        }
    }
    const bool guess_body = given == 0;
    Pose hand_pose[2];
    float hand_curl[2][5] = {};
    bool hand_ok[2] = {false, false};
    for (int h = 0; h < 2; h++) {
        const HandInput& hi = frame.hand[h];
        if (m_shown_valid[h] && finite_pose(m_shown[h])) {
            hand_pose[h] = m_shown[h];
            std::copy(m_shown_curl[h], m_shown_curl[h] + 5, hand_curl[h]);
            hand_ok[h] = true;
        } else if (hi.valid && finite_pose(hi.grip)) {
            hand_pose[h] = hi.grip;
            for (int f = 0; f < 5; f++) hand_curl[h][f] = std::isfinite(hi.curl[f]) ? hi.curl[f] : 0.0f;
            hand_ok[h] = true;
        }
        if (!hand_ok[h]) continue;
        s.ncaps += hand_capsules(hand_pose[h], h == 0, hand_curl[h], m_size, guess_body, shoulder_of(d.eye, h),
                                 s.caps + s.ncaps, kCapsMax - s.ncaps);
    }
    if (guess_body) {
        const Vec3 neck = quest::neck_of(d.eye);
        const Vec3 down{0, -1, 0};
        if (s.ncaps < kCapsMax) s.caps[s.ncaps++] = BodyCapsule{neck + down * 0.12f, neck + down * 0.75f, 0.17f};
        if (s.ncaps < kCapsMax) s.caps[s.ncaps++] = BodyCapsule{neck + down * 0.75f, neck + down * 1.55f, 0.15f};
    }
    // the rings round each hand's palm (as drawn), square to the eye's ray through it
    for (int h = 0; h < 2; h++) {
        if (!hand_ok[h] || !frame.hand[h].valid) continue;
        const Vec3 centre = apply(hand_base(hand_pose[h], h == 0), palm_middle(m_size));
        const Vec3 ray = centre - d.eye.position;
        if (!finite3(centre) || quest::length(ray) < 0.08f) continue;
        const Vec3 dir = norm3(ray);
        Vec3 e1 = cross3(dir, up);
        if (quest::length(e1) < 1e-3f) e1 = cross3(dir, quest::rotate(d.eye.orientation, Vec3{1, 0, 0}));
        e1 = norm3(e1);
        const Vec3 e2 = cross3(e1, dir);
        Vec3 pts[kHandProbes];
        int np = 0;
        pts[np++] = centre;
        for (int k = 0; k < kRings; k++)
            for (int i = 0; i < kRingN[k] && np < kHandProbes; i++) {
                const float a = 6.2831853f * (static_cast<float>(i) + 0.5f * static_cast<float>(k)) / kRingN[k];
                pts[np++] = centre + (e1 * std::cos(a) + e2 * std::sin(a)) * (kRingR[k] * m_size);
            }
        for (int i = 0; i < np && s.web_n + s.n < kProbeMax; i++) {
            const Vec3 e = apply(view, pts[i]);  // eye space: -Z ahead
            const float dist = -e.z;
            if (!(dist > 0.05f)) continue;
            const float x = e.x / dist, y = e.y / dist;
            const float u = (x - tl) / (tr - tl), v = (y - td) / (tu - td);
            if (!(u >= 0 && u <= 1 && v >= 0 && v <= 1)) continue;
            uv[s.web_n + s.n][0] = d.flip_x ? 1.0f - u : u;  // the copy is in the scene's orientation (DepthSpace)
            uv[s.web_n + s.n][1] = d.flip_y ? 1.0f - v : v;
            Probe& p = s.p[s.n++];
            p.hand = h;
            p.ray = quest::rotate(d.eye.orientation, Vec3{x, y, -1.0f});
        }
        s.hand_asked[h] = true;
        s.centre[h] = centre;
    }
    for (int i = 0; i < s.n; i++) m_stats.asked[s.p[i].hand]++;
    return s.web_n + s.n;
}

constexpr float kOwnBodyNear = 1.0f;  // metres ahead of the eye: what a web's points meet nearer is his own body

bool Overlay::web_answer(int h, int& id, RayAnswer& out) {
    if (h < 0 || h > 1 || !m_web_answer_new[h]) return false;
    m_web_answer_new[h] = false;
    id = m_web_answer_id[h];
    out = m_web_answer[h];
    return true;
}

void Overlay::take(int slot, const float* depth) {
    if (slot < 0 || slot >= kSets || depth == nullptr) return;
    const ProbeSet& s = m_sets[slot];
    // 0.6.4 the webs' shots first: the first point that lies behind what the picture shows there, the one before it in
    // front: a surface between them. Something thin or near that only hides the ray from the eye is passed over.
    for (int h = 0; h < 2; h++) {
        if (!s.web_asked[h]) continue;
        RayAnswer a;
        float t0 = -1, f0 = 0, t_prev = 0;
        for (int i = 0; i < s.web_n && !a.hit; i++) {
            const WebProbe& p = s.w[i];
            if (p.hand != h || !std::isfinite(depth[i])) continue;
            const float apart = p.t - t_prev;  // (from the point before it, seen or hidden)
            t_prev = p.t;
            const float dist = depth[i] >= 0.99999f ? 1e6f : depth_to_distance(s.space, std::max(depth[i], 0.0f));
            if (!(dist > kOwnBodyNear)) continue;  // his own arm or hand in front of it: says nothing of the world
            a.seen++;
            const float f = dist - p.eye_dist;
            if (f > 0) {
                t0 = p.t, f0 = f;
            } else if (t0 < 0 && -f <= 3.0f) {  // the first point the picture had is behind it already: met before it
                a.hit = true;
                a.lo = 0, a.hi = p.t;
                a.dist = p.t * dist / std::max(p.eye_dist, 1e-3f);
            } else if (t0 >= 0 && -f <= std::max(2.0f * apart, 3.0f)) {
                a.hit = true;
                a.lo = t0, a.hi = p.t;
                const float before = std::min(f0, 2.0f * (p.t - t0));
                a.dist = t0 + (p.t - t0) * before / std::max(before - f, 1e-4f);
            }
        }
        m_web_answer[h] = a;
        m_web_answer_id[h] = s.web_id[h];
        m_web_answer_new[h] = true;
    }
    if (!s.hand_asked[0] && !s.hand_asked[1]) return;
    depth += s.web_n;
    m_answers++;
    m_stats.answers++;
    {
        const float dn = depth_to_distance(s.space, 0.0f), df = depth_to_distance(s.space, 1.0f);
        if (std::isfinite(dn) && std::isfinite(df)) m_stats.depth_near = dn, m_stats.depth_far = df;
    }
    // 0.6.0: the answer is as the room lay in the world when it was asked: carried into the room as it lies now
    const bool carry = world_ok(s.world) && world_ok(m_world);
    if (carry) {
        bool cut = false;
        world_moved(s.world, m_world, s.space.eye.position, cut);
        if (cut) return;  // asked before a jump of the world: what it saw is not here any more
    }
    const auto now_room = [&](Vec3 p) { return carry ? carried(s.world, m_world, p) : p; };
    Vec3 pts[2][kProbeMax], past[2][kProbeMax];
    int np[2] = {0, 0}, npast[2] = {0, 0}, own[2] = {0, 0};
    const Vec3 eye_then = s.space.eye.position;
    const Vec3 eye = now_room(eye_then);
    for (int i = 0; i < s.n; i++) {
        const Probe& pr = s.p[i];
        const int h = pr.hand;
        const float d = depth[i];
        if (std::isfinite(d) && d >= 0.99999f) {  // nothing drawn there: the ray went past the hand
            m_stats.nothing[h]++;
            const Vec3 far = eye_then + pr.ray * 30.0f;
            if (finite3(far) && npast[h] < kProbeMax) past[h][npast[h]++] = now_room(far);
            continue;
        }
        if (!(d >= 0.0f && d < 0.99999f)) continue;  // not a number
        const float dist = depth_to_distance(s.space, d);
        if (!(dist > 0.02f && dist < 1000.0f)) continue;
        const Vec3 p = eye_then + pr.ray * dist;
        if (!finite3(p)) continue;
        bool mine = false;
        for (int c = 0; c < s.ncaps && !mine; c++) mine = in_capsule(s.caps[c], p);
        const bool at_hand = quest::length(p - s.centre[h]) <= kNear;
        if (mine) {  // his own body (counted at the hand only, as before), never a ray past it
            if (at_hand) own[h]++;
            continue;
        }
        if (!at_hand) {  // a surface out of the hand's reach (the floor past a table)
            m_stats.far[h]++;
            if (npast[h] < kProbeMax) past[h][npast[h]++] = now_room(p);
            continue;
        }
        m_stats.seen[h]++;
        pts[h][np[h]++] = now_room(p);
    }
    for (int h = 0; h < 2; h++) {
        if (!s.hand_asked[h]) continue;
        m_own_hits[h] = own[h];
        m_stats.own[h] += own[h];
        Solids fit;
        Kept& k = m_kept[h];
        if (!fit_solids(pts[h], np[h], past[h], npast[h], eye, fit)) {
            k = Kept{};  // an answer and no surface at the hand: free air
            m_stats.none[h]++;
            continue;
        }
        m_stats.fits[h]++;
        if (fit.n == 2 && fit.implied) m_stats.implied[h]++;
        else if (fit.n == 2 && fit.convex) m_stats.edges[h]++;
        else if (fit.n == 2) m_stats.corners[h]++;
        // eased into the last fit when it was near (within about 25 degrees and 3 cm)
        if (k.age <= kPlaneKeep && k.s.n == fit.n && k.s.convex == fit.convex && k.s.implied == fit.implied) {
            bool close = true;
            for (int i = 0; i < fit.n; i++)
                close = close && dot3(k.s.p[i].n, fit.p[i].n) > 0.9f && std::fabs(side_of(k.s.p[i], fit.p[i].at)) < 0.03f;
            if (close)
                for (int i = 0; i < fit.n; i++) {
                    fit.p[i].n = norm3(lerp3(k.s.p[i].n, fit.p[i].n, 0.5f));
                    fit.p[i].at = lerp3(k.s.p[i].at, fit.p[i].at, 0.5f);
                }
        }
        k.s = fit;
        k.age = 0;
        if (m_answers < 100000 && !m_told_fit[h]) {
            m_told_fit[h] = true;
            LOGI("overlay: the touch found a surface at the %s hand: %d plane(s)%s, %d points within %.1f mm, %d of "
                 "his own left out%s",
                 h == 0 ? "left" : "right", fit.n,
                 fit.n == 2 ? (fit.implied ? " (an edge, its front face implied)" : fit.convex ? " (an edge)" : " (a corner)")
                            : "",
                 fit.points, fit.rms * 1000.0f, own[h], carry ? " (carried with the world)" : "");
        }
    }
}

void Overlay::touch_adjust(int h, HandInput& hand) {
    if (h < 0 || h > 1) return;
    if (!hand.valid || !finite_pose(hand.grip)) {
        m_shown_valid[h] = false;
        m_contact[h] = false;
        m_push[h] = Vec3{0, 0, 0};
        std::fill(m_finger_off[h], m_finger_off[h] + 5, 0.0f);
        return;
    }
    float want[5];
    for (int f = 0; f < 5; f++) want[f] = std::isfinite(hand.curl[f]) ? std::clamp(hand.curl[f], 0.0f, 1.0f) : 0.0f;
    static const Solids kNone{};
    const Solids& so = m_on && m_kept[h].age <= kPlaneKeep ? m_kept[h].s : kNone;
    const bool left = h == 0;
    Pose pose = hand.grip;
    float clear = 1.0f;
    if (so.n > 0) {
        Vec3 push = palm_push(so, hand_base(pose, left), want, m_size, m_back, m_head_valid,
                              m_head_valid ? shoulder_of(m_head, h) : Vec3{}, m_face[h], &clear);
        if (!finite3(push) || quest::length(push) > 2.0f * kPushMost) push = Vec3{0, 0, 0}, clear = 1.0f;
        m_push[h] = push;
    } else {
        // no surface known: eased back to the hand as tracked
        m_push[h] = m_push[h] * 0.5f;
        if (!finite3(m_push[h]) || quest::length(m_push[h]) < 1e-3f) m_push[h] = Vec3{0, 0, 0};
    }
    pose.position = pose.position + m_push[h];
    const Mat4 base = hand_base(pose, left);
    // the palm faces a surface it is near: the fingers curl on over it
    bool wrap = false;
    if (so.n > 0 && clear < 0.05f) {
        const Vec3 palm = norm3(apply_dir(base, Vec3{-1, 0, 0}));
        for (int k = 0; k < so.n; k++) wrap = wrap || dot3(palm, so.p[k].n) < -0.5f;
    }
    bool met = false;
    float curl[5];
    for (int f = 0; f < 5; f++) {
        bool m = false;
        curl[f] = world_finger(f, want[f], m_finger_off[h][f], base, so, wrap, m_size, m_back, m);
        met = met || m;
    }
    if (!finite3(pose.position)) {  // never NaN: the hand as tracked
        m_push[h] = Vec3{0, 0, 0};
        pose = hand.grip;
    }
    hand.grip.position = pose.position;
    std::copy(curl, curl + 5, hand.curl);
    m_contact[h] = so.n > 0 && (clear < kPalmGap + 0.006f || met || quest::length(m_push[h]) > 0.002f);
    m_stats.frames[h]++;
    if (m_contact[h]) {
        const float pushed = quest::length(m_push[h]);
        m_stats.touching[h]++;
        if (std::isfinite(pushed)) {
            m_stats.push_sum[h] += pushed;
            m_stats.push_most[h] = std::max(m_stats.push_most[h], pushed);
        }
    }
    m_shown[h] = pose;
    std::copy(curl, curl + 5, m_shown_curl[h]);
    m_shown_valid[h] = true;
}

void Overlay::set_back_bend(float least) {
    m_back = std::isfinite(least) ? std::clamp(least, kBackMost, 0.0f) : 0.0f;
}

void Overlay::reset() {
    m_ready = false;
    m_failed = false;
    m_vig_prog = m_probe_prog = m_web_prog = m_web_vao = m_web_vbo = 0;
    m_quad_vao = 0;
    m_fbo = 0;
    m_probe_fbo = m_probe_tex = 0;
    for (int i = 0; i < kSets; i++) {
        m_pbo[i] = 0;
        m_fence[i] = nullptr;
        m_sets[i].n = 0;
        m_sets[i].hand_asked[0] = m_sets[i].hand_asked[1] = false;
    }
    for (int h = 0; h < 2; h++) m_kept[h] = Kept{};
}

#ifndef TVR_OVERLAY_NO_GL
bool Overlay::ensure() {
    if (m_ready) return true;
    if (m_failed) return false;
    m_vig_prog = link(kQuadVs, kVignetteFs);
    m_probe_prog = link(kQuadVs, kProbeFs);
    if (m_vig_prog == 0 || m_probe_prog == 0) {
        m_failed = true;
        LOGE("overlay: off (its shaders)");
        return false;
    }
    glGenVertexArrays(1, &m_quad_vao);
    m_web_prog = link(kWebVs, kWebFs);  // (0: no strand of the port's, the game's own line alone)
    glGenVertexArrays(1, &m_web_vao);
    glGenBuffers(1, &m_web_vbo);
    glBindVertexArray(m_web_vao);
    glBindBuffer(GL_ARRAY_BUFFER, m_web_vbo);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(StrandVertex), nullptr);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(StrandVertex), reinterpret_cast<void*>(16));
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glGenFramebuffers(1, &m_fbo);
    // the probes' answers
    glGenTextures(1, &m_probe_tex);
    glBindTexture(GL_TEXTURE_2D, m_probe_tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, kProbeMax, 1);
    glGenFramebuffers(1, &m_probe_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, m_probe_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_probe_tex, 0);
    glGenBuffers(kSets, m_pbo);
    for (unsigned b : m_pbo) {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, b);
        glBufferData(GL_PIXEL_PACK_BUFFER, kProbeMax * 4, nullptr, GL_STREAM_READ);
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    m_ready = true;
    LOGI("overlay: the touch and the comfort ready");
    return true;
}

OverlayTouch Overlay::prepare(OverlayFrame& frame, double now) {
    (void)now;
    const OverlayTouch t = begin(frame);
    if (!ensure()) return t;
    // the queued probes whose answers are in, oldest first
    for (int k = 0; k < kSets; k++) {
        const int slot = (m_probe_slot + k) % kSets;
        if (m_fence[slot] == nullptr) continue;
        const GLenum st = glClientWaitSync(static_cast<GLsync>(m_fence[slot]), 0, 0);
        if (st != GL_ALREADY_SIGNALED && st != GL_CONDITION_SATISFIED) continue;
        glDeleteSync(static_cast<GLsync>(m_fence[slot]));
        m_fence[slot] = nullptr;
        glBindBuffer(GL_PIXEL_PACK_BUFFER, m_pbo[slot]);
        const auto* px =
            static_cast<const unsigned char*>(glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, kProbeMax * 4, GL_MAP_READ_BIT));
        if (px != nullptr) {
            float depth[kProbeMax];
            const int n = std::min(m_sets[slot].web_n + m_sets[slot].n, kProbeMax);
            for (int i = 0; i < n; i++)
                depth[i] = px[i * 4] / 255.0f + px[i * 4 + 1] / 65025.0f + px[i * 4 + 2] / 16581375.0f;
            glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
            take(slot, depth);
        }
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    }
    return t;
}

void Overlay::draw_eye(const OverlayFrame& frame, unsigned texture, int w, int h, const Pose& eye,
                       const float fov[4], int which) {
    if (texture == 0 || w <= 0 || h <= 0) return;
    StrandVertex strand[2][kStrandVertices];
    int corners[2] = {0, 0};
    if (finite_pose(eye)) {
        for (int i = 0; i < 2; i++) corners[i] = build_strand(frame.web[i], eye, fov, h, strand[i]);
    }
    const bool webs = corners[0] + corners[1] > 0;
    if (frame.vignette <= 0.001f && frame.blink <= 0.001f && !webs) return;
    if (!ensure()) return;
    glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    glViewport(0, 0, w, h);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
    glBlendEquation(GL_FUNC_ADD);
    if (webs && m_web_prog != 0) {
        const DepthSpace& d = frame.depth;
        const unsigned depth = which >= 0 && which < 2 ? frame.eye_depth[which] : 0;
        glUseProgram(m_web_prog);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, d.valid ? depth : 0);
        glUniform1i(uloc(m_web_prog, "u_depth"), 0);
        glUniform1i(uloc(m_web_prog, "u_hide"), d.valid && depth != 0 ? 1 : 0);
        glUniform2f(uloc(m_web_prog, "u_turn"), d.flip_x ? 1.0f : 0.0f, d.flip_y ? 1.0f : 0.0f);
        glUniform4f(uloc(m_web_prog, "u_rows"), d.p22, d.p23, d.p32, d.p33);
        glUniform4f(uloc(m_web_prog, "u_view"), d.forward, d.scale, 1.0f / static_cast<float>(w),
                    1.0f / static_cast<float>(h));
        glBindVertexArray(m_web_vao);
        glBindBuffer(GL_ARRAY_BUFFER, m_web_vbo);
        for (int i = 0; i < 2; i++) {
            if (corners[i] < 3) continue;
            glBufferData(GL_ARRAY_BUFFER, corners[i] * static_cast<GLsizeiptr>(sizeof(StrandVertex)), strand[i],
                         GL_STREAM_DRAW);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, corners[i]);
        }
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    if (frame.vignette <= 0.001f && frame.blink <= 0.001f) {
        glDisable(GL_BLEND);
        glBindVertexArray(0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return;
    }
    glUseProgram(m_vig_prog);
    glUniform1f(uloc(m_vig_prog, "u_amount"), std::clamp(frame.vignette, 0.0f, 1.0f));
    glUniform1f(uloc(m_vig_prog, "u_blink"), std::clamp(frame.blink, 0.0f, 1.0f));
    glBindVertexArray(m_quad_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDisable(GL_BLEND);
    glBindVertexArray(0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void Overlay::probe(const OverlayFrame& frame) {
    const bool webs = frame.web_ray[0].on || frame.web_ray[1].on;
    if ((!frame.touch && !webs) || !frame.depth.valid || frame.depth.depth_texture == 0 || !ensure()) return;
    const int slot = m_probe_slot;
    if (m_fence[slot] != nullptr) {  // its last answer never came: dropped
        glDeleteSync(static_cast<GLsync>(m_fence[slot]));
        m_fence[slot] = nullptr;
    }
    float uv[kProbeMax][2] = {};
    const int n = ask(slot, frame, uv);
    if (n == 0) return;
    glBindFramebuffer(GL_FRAMEBUFFER, m_probe_fbo);
    glViewport(0, 0, kProbeMax, 1);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(m_probe_prog);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, frame.depth.depth_texture);
    glUniform1i(uloc(m_probe_prog, "u_depth"), 0);
    glUniform2fv(uloc(m_probe_prog, "u_uv[0]"), kProbeMax, &uv[0][0]);
    glUniform1i(uloc(m_probe_prog, "u_count"), n);
    glBindVertexArray(m_quad_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, m_pbo[slot]);
    glReadPixels(0, 0, kProbeMax, 1, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    m_fence[slot] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glBindVertexArray(0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    m_probe_slot = (slot + 1) % kSets;
}
#endif

}  // namespace tvr
