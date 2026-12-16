// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR 0.6.1: the game's minimap as the owner wants it (option "minimap", settings.h):
//   0 near objectives (the default): on the HUD only near the mission's objective (shown within 120 m, hidden beyond
//     160 m, fading 0.4 s) or in a fight; hidden while he swings around the city far from one
//   1 on his wrist: never on the HUD; a small disc on the underside of his forearm, shown while he turns it to his
//     eyes and looks at it (palm up, the disc within 25 degrees of the view's middle for 0.2 s; either hand)
//   2 always on the HUD, the game's own (0.6.0)
//
// The objective is the one the game's own 3D arrow points at (session 19, proven in the game's code; file addresses,
// guest = file + 0x1000000):
//  - the arrow object, global 0x134feb8 (0x400684..0x400698 load it, null-checked, and call its update 0x333e30);
//  - 0x333e30: the target's id is [A+0x2f4] when the mission code set one ([A+0x2f2] != 0), else the minimap widget's
//    own tracked circle [W+0x548] (W = [[state]+0x24]+0x10]; the in-game state is the global 0x134fa70, set by its
//    constructor at 0x20d8d8);
//  - id >= -100 (0x333ef8 `cmn r9,#100; bge`): the entity is 0x413130(u32[0x134f4b8], id), a std::map<int, Entity*>
//    at [p+0x64] (header +4, root +8); id < -100: 0x51e2e4(u32[0x134feb4], id), the same map with header p+0xc, root
//    p+0x10. Nodes (libstdc++ _Rb_tree): left +8, right +0xc, key +0x10 (int, signed compares), value +0x14;
//  - the arrow's "%d m" text (0x334134..0x3341ac): |player+0x20 - entity+0x20| * 0.01 (0x3342cc), the player the
//    global 0x134f4b0. World units are centimetres.
// The disc on the HUD: the interface's 1136 x 640 stage, the "MiniMap" clip at (107, 105), the map, its ring and the
// markers on its rim within 106 (the SWF, session 17). Only those pixels are faded (a second pass over the HUD's copy);
// a banner or a full-screen flash over the corner (drawn along the line right of it) shows them as they are.
//
// The pure parts (the map walk, the hysteresis, the glance) are inline here for the PC test (tests/minimap_test.cpp);
// the guest reads and the GL passes are minimap.cpp's.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "rig.h"

namespace tvr::minimap {

// ---- the disc on the HUD (the interface's stage units, y down)
inline constexpr float kStageW = 1136.0f, kStageH = 640.0f;
inline constexpr float kDiscX = 107.0f, kDiscY = 105.0f;
inline constexpr float kDiscInner = 104.0f;  // all of the map, its ring and rim markers inside (faded fully)
inline constexpr float kDiscOuter = 110.0f;  // untouched beyond (the skill icons' arc hugs the ring from ~117)
// "something over the corner": samples along x = 256 (right of the skill arc, ~245; empty in plain play) from y 8 to 208;
// that many or more drawn (alpha over 0.25) is a banner (BossComing: y 9..150) or a flash (Hurt, White): disc shown
inline constexpr float kCornerX = 256.0f, kCornerY0 = 8.0f, kCornerY1 = 208.0f;
inline constexpr int kCornerSamples = 11, kCornerCovered = 3;

// ---- the game's memory (file addresses; + kGameLoadBias in the guest)
inline constexpr std::uint32_t kArrowGlobal = 0x134feb8, kArrowSet = 0x2f2, kArrowId = 0x2f4;
inline constexpr std::uint32_t kGameStateGlobal = 0x134fa70, kStateHud = 0x24, kHudMinimap = 0x10, kMinimapId = 0x548;
inline constexpr std::uint32_t kMinimapFrame = 0x4b4;  // 9 floats to 0x4d4: the world's rect and the map's (the log)
inline constexpr std::uint32_t kEntitiesGlobal = 0x134f4b8, kEntitiesMap = 0x64, kMapHeader = 4, kMapRoot = 8;
inline constexpr std::uint32_t kOthersGlobal = 0x134feb4, kOthersHeader = 0xc, kOthersRoot = 0x10;
inline constexpr std::uint32_t kPlayerGlobal = 0x134f4b0, kPosition = 0x20;
inline constexpr std::uint32_t kNodeLeft = 8, kNodeRight = 0xc, kNodeKey = 0x10, kNodeValue = 0x14;
inline constexpr std::int32_t kNoId = -1, kSplitId = -100;
inline constexpr int kMaxDepth = 64;      // a red-black tree of 2^32 nodes is under 64 deep
inline constexpr float kUnitsToMetres = 0.01f;  // the arrow's own text (0x3342cc)

// The game's own lookup (0x413130, 0x51e2e4): the lower bound of `key` from `root`, found when its key is `key`.
// `read(address, u32&)` is a guest read that may fail. 1 found (`value`), 0 not there, -1 unreadable or not a tree.
template <class Read>
inline int map_find(Read&& read, std::uint32_t header, std::uint32_t root, std::int32_t key, std::uint32_t& value) {
    value = 0;
    std::uint32_t best = header, node = root;
    for (int depth = 0; node != 0; depth++) {
        if (depth >= kMaxDepth || node == header) return -1;
        std::uint32_t k = 0;
        if (!read(node + kNodeKey, k)) return -1;
        if (static_cast<std::int32_t>(k) < key) {
            if (!read(node + kNodeRight, node)) return -1;
        } else {
            best = node;
            if (!read(node + kNodeLeft, node)) return -1;
        }
    }
    if (best == header) return 0;
    std::uint32_t k = 0;
    if (!read(best + kNodeKey, k)) return -1;
    if (static_cast<std::int32_t>(k) != key) return 0;
    if (!read(best + kNodeValue, value)) return -1;
    return value != 0 ? 1 : 0;
}

// ---- near an objective: the HUD's disc (option 0)
inline constexpr float kShowWithin = 120.0f;  // metres
inline constexpr float kHideBeyond = 160.0f;
inline constexpr float kFadeSeconds = 0.4f;

enum class Seen { kUnread, kNone, kKnown };

// The disc's fade from what the objective read saw: shown within kShowWithin, hidden beyond kHideBeyond, as it was in
// between; no objective hides it; a fight shows it; unread (the arrow's object not there, a read failed) shows it, as
// the game has it (a broken read never hides the game's map for good).
struct NearObjective {
    bool near = true;
    float alpha = 1.0f;
    float update(float dt, Seen seen, float metres, bool fight) {
        if (seen == Seen::kKnown && std::isfinite(metres) && metres >= 0.0f) {
            if (metres <= kShowWithin) near = true;
            else if (metres >= kHideBeyond) near = false;
        } else if (seen == Seen::kNone) {
            near = false;
        } else if (seen == Seen::kUnread) {
            near = true;
        }
        const float target = (near || fight) ? 1.0f : 0.0f;
        const float step = std::clamp(std::isfinite(dt) ? dt : 0.0f, 0.0f, 0.1f) / kFadeSeconds;
        alpha = alpha < target ? std::min(target, alpha + step) : std::max(target, alpha - step);
        return alpha;
    }
};

// ---- on the wrist (option 1)
inline constexpr float kWristDiameter = 0.07f;   // metres
inline constexpr float kWristUpArm = 0.055f;     // from the wrist joint up the forearm
inline constexpr float kWristOut = 0.03f;        // out of the forearm's underside (the palm's side)
inline constexpr float kLookEnterDeg = 25.0f;    // the disc this near the view's middle...
inline constexpr float kLookStayDeg = 35.0f;     // ... and kept while within this
inline constexpr float kFacingEnter = 0.55f;     // its face toward the eyes: cos of 57 degrees off them
inline constexpr float kFacingStay = 0.30f;      // ... kept to 72
inline constexpr float kGlanceHold = 0.2f;       // seconds looked at before it shows
inline constexpr float kGlanceLeave = 0.2f;      // seconds looked away before it goes
inline constexpr float kWristFadeSeconds = 0.15f;
inline constexpr float kGlanceNear = 0.12f, kGlanceFar = 0.9f;  // the disc's distance from the eyes (a hand at hand)

namespace detail {
inline float dot(quest::Vec3 a, quest::Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline quest::Vec3 cross(quest::Vec3 a, quest::Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline quest::Vec3 unit(quest::Vec3 a) {
    const float l = quest::length(a);
    return l > 1e-6f && std::isfinite(l) ? a * (1.0f / l) : quest::Vec3{0, 0, 0};
}
// The rotation whose columns are x, y, z (orthonormal).
inline quest::Quat from_axes(quest::Vec3 x, quest::Vec3 y, quest::Vec3 z) {
    const float tr = x.x + y.y + z.z;
    quest::Quat q;
    if (tr > 0) {
        const float s = std::sqrt(tr + 1.0f) * 2.0f;
        q = {(y.z - z.y) / s, (z.x - x.z) / s, (x.y - y.x) / s, 0.25f * s};
    } else if (x.x > y.y && x.x > z.z) {
        const float s = std::sqrt(1.0f + x.x - y.y - z.z) * 2.0f;
        q = {0.25f * s, (y.x + x.y) / s, (z.x + x.z) / s, (y.z - z.y) / s};
    } else if (y.y > z.z) {
        const float s = std::sqrt(1.0f + y.y - x.x - z.z) * 2.0f;
        q = {(y.x + x.y) / s, 0.25f * s, (z.y + y.z) / s, (z.x - x.z) / s};
    } else {
        const float s = std::sqrt(1.0f + z.z - x.x - y.y) * 2.0f;
        q = {(z.x + x.z) / s, (z.y + y.z) / s, 0.25f * s, (x.y - y.x) / s};
    }
    return q;
}
}  // namespace detail

// The disc on a forearm's underside, from the hand's frame (overlay.h glove_frame, tracking space): its middle, and its
// axes: z out of the underside (the palm's side: -back), y along the forearm toward the fingers (the map's top, as a
// watch worn on the inside of the wrist reads), x = y cross z.
struct WristDisc {
    bool valid = false;
    quest::Vec3 centre, x, y, z;
    quest::Pose pose() const { return quest::Pose{centre, detail::from_axes(x, y, z)}; }
};

inline WristDisc wrist_disc(quest::Vec3 wrist, quest::Vec3 fingers, quest::Vec3 back) {
    WristDisc d;
    const quest::Vec3 z = detail::unit(back * -1.0f);
    const quest::Vec3 f = detail::unit(fingers);
    const quest::Vec3 y = detail::unit(f - z * detail::dot(f, z));
    if (quest::length(z) < 0.5f || quest::length(y) < 0.5f) return d;
    d.z = z;
    d.y = y;
    d.x = detail::cross(y, z);
    d.centre = wrist - f * kWristUpArm + z * kWristOut;
    d.valid = std::isfinite(d.centre.x) && std::isfinite(d.centre.y) && std::isfinite(d.centre.z);
    return d;
}

// Whether `d` is glanced at from `eye` looking along `forward` (unit): within `max_deg` of the view's middle, its face
// turned to the eyes at least `min_facing` (cos), at a hand's distance. `angle_deg` its angle off the view's middle.
inline bool glanced(const WristDisc& d, quest::Vec3 eye, quest::Vec3 forward, float max_deg, float min_facing,
                    float* angle_deg = nullptr) {
    if (!d.valid) return false;
    const quest::Vec3 to = d.centre - eye;
    const float dist = quest::length(to);
    if (!(dist >= kGlanceNear && dist <= kGlanceFar)) return false;
    const quest::Vec3 dir = to * (1.0f / dist);
    const float c = std::clamp(detail::dot(dir, detail::unit(forward)), -1.0f, 1.0f);
    const float deg = std::acos(c) * 57.29578f;
    if (angle_deg != nullptr) *angle_deg = deg;
    return deg <= max_deg && detail::dot(d.z, dir * -1.0f) >= min_facing;
}

// The glance over time: shown after kGlanceHold looked at, gone after kGlanceLeave looked away, fading; the hand it
// shows on kept while it shows (and fades). `hand` -1: on neither.
struct WristGlance {
    bool shown = false;
    int hand = -1;
    int candidate = -1;
    float held = 0, away = 0, alpha = 0;
    long glances = 0;  // times it came up (the log)

    void update(float dt, const WristDisc disc[2], quest::Vec3 eye, quest::Vec3 forward) {
        dt = std::clamp(std::isfinite(dt) ? dt : 0.0f, 0.0f, 0.1f);
        if (shown) {
            if (hand >= 0 && glanced(disc[hand], eye, forward, kLookStayDeg, kFacingStay)) away = 0;
            else away += dt;
            if (away >= kGlanceLeave) shown = false;
        }
        if (!shown) {
            int best = -1;
            float best_deg = 1e9f;
            for (int h = 0; h < 2; h++) {
                float deg = 0;
                if (glanced(disc[h], eye, forward, kLookEnterDeg, kFacingEnter, &deg) && deg < best_deg) {
                    best = h;
                    best_deg = deg;
                }
            }
            if (best >= 0 && best == candidate) {
                held += dt;
            } else {
                candidate = best;
                held = best >= 0 ? dt : 0.0f;
            }
            if (candidate >= 0 && held >= kGlanceHold) {
                shown = true;
                hand = candidate;
                away = 0;
                glances++;
            }
        }
        const float target = shown ? 1.0f : 0.0f, step = dt / kWristFadeSeconds;
        alpha = alpha < target ? std::min(target, alpha + step) : std::max(target, alpha - step);
        if (!shown && alpha <= 0.0f) hand = -1;
    }
};

// ---- the guest and GL parts (minimap.cpp; the headset build)
struct Objective {
    Seen seen = Seen::kUnread;
    int source = 0;              // 1 the arrow's target (the mission's, or the nearest mission in free roam), 2 the map's
    std::int32_t id = kNoId;
    std::uint32_t entity = 0;
    float pos[3] = {}, player[3] = {};
    float metres = -1.0f;
    const char* why = "";        // where an unread or no-objective reading stopped (the log)
};
// Guest reads only (process_vm_readv: a wrong pointer is a failed read, never a crash), every walk bounded.
Objective read_objective();
// The minimap widget's frame (W+0x4b4..0x4d4, 9 floats: the world's rect and the map's), for the log; false: unread.
bool read_map_frame(float out[9]);

// The GL thread, after the HUD's picture was copied to the panel's (`panel_tex`, pw x ph): the disc's pixels times
// `alpha` (0..1; 1 does nothing), unless something is drawn over the corner in `hud_tex` (the HUD's own picture).
void fade_panel_disc(unsigned panel_tex, int pw, int ph, unsigned hud_tex, float alpha);
// The disc out of `hud_tex` into `dst_tex` (w x h), round, times `alpha`, premultiplied: the wrist's picture.
void draw_wrist_disc(unsigned dst_tex, int w, int h, unsigned hud_tex, float alpha);
// A new GL context: the old one's objects are gone.
void gl_reset();

}  // namespace tvr::minimap
