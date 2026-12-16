// SPDX-License-Identifier: GPL-3.0-or-later
// 0.6.4 Physics swinging, the swing itself (the owner: "shouldnt really feel like a reel but more like actual swinging,
// like SpidyVR: if you just hold on to it momentum takes you up, if you yank strong you web zip, you can grab the web to
// pull yourself up with either hand"). His speed is the port's: gravity, and ropes that only pull.
//   - a rope is a one-sided limit on how far the hand that holds it may be from where the web sticks: past it, only the
//     part of his speed going away from there is taken. What goes along the arc stays: down, through, up the other side.
//   - it stays taut: where he comes nearer, the rope is that much shorter from then on; what his own hand made slack by
//     reaching along it is kept for the hand to draw back first.
//   - it is held in a HAND: the hand drawn back along it moves him as far and as fast as the hand moves. Nothing winds in.
//   - a hand a little higher on the same rope bears him alone: hand over hand.
//   - coming down near the street on a web he skims it: the fall is turned along the ground, its speed kept.
// After SpidyVR (GPL-3.0, IlyaMez: swing.cpp, the tension-only rope, the hand's pull, the yank, the skim) and Jamie Fristrom's
// account of Spider-Man 2 (2004): a tether is the inside of a sphere, take the slack in, let nothing canned eat momentum.
// Pure functions (tests/swing_test.cpp): metres, metres a second, the game's world; swing_drive.cpp drives the game with it.
#pragma once
#include <algorithm>
#include <cmath>

#include "xr.h"

namespace tvr {

struct SwingTuning {
    float fall = 17.0f;        // gravity going down (m/s2): the classic Spider-Man games' weight, not the earth's
    float rise = 13.0f;        // ... and going up on a web: a swing gains a little each time ("Boosted")
    float steer = 4.0f;        // the stick (m/s2, level): turns a swing, hardly speeds it
    float most = 45.0f;        // the fastest he goes (the game's own swing: 55)
    float ground_turn = 24.0f; // how hard a fall is turned along the street (m/s2)
    float ground_clear = 1.1f; // ... so that his feet pass this far over it
};
inline SwingTuning swing_tuning(bool boosted) {
    SwingTuning t;
    if (!boosted) t.fall = t.rise = 13.0f;  // "Real": as high as he came from, no higher
    return t;
}

constexpr float kRopeLeast = 1.2f;       // metres: no rope is shorter
constexpr float kRopeGive = 0.08f;       // it is drawn taut again only past this (no ratchet from the steps' own error)
constexpr float kHandSlack = 0.8f;       // the most a hand's reach leaves slack
constexpr float kHandFastest = 8.0f;     // m/s a hand pulls him at most
constexpr float kYankSpeed = 1.7f;       // a yank: the hand back along its web this fast (SpidyVR 1.3) ...
constexpr float kYankTravel = 0.14f;     // ... and this far ...
constexpr float kYankWithin = 0.25f;     // ... within this
constexpr float kYankRest = 0.8f;        // seconds before that hand yanks again
constexpr float kZipPerYank = 3.8f;      // the zip: this times the hand's speed ...
constexpr float kZipLeast = 7.0f;
constexpr float kZipMost = 16.0f;        // ... m/s toward where the web sticks

// One hand's hold on a web this step.
struct RopeHold {
    bool on = false;
    int id = 0;          // another hold (a new web, or taken again elsewhere): another number
    quest::Vec3 anchor;  // where it sticks
    quest::Vec3 hand;    // the hand, from the point of him the game moves
};

struct SwingIn {
    RopeHold hold[2];
    quest::Vec3 up{0, 0, 1};
    quest::Vec3 steer;        // level, 0..1
    float height = NAN;       // his feet over what is under him (not finite: nothing near)
    bool wall = false;
    quest::Vec3 wall_out;     // away from it, unit
};

struct SwingState {
    quest::Vec3 v;            // his speed
    quest::Vec3 move;         // ... and what to move him at for this step (the ropes' corrections with it)
    float length[2] = {0, 0}; // each hold's rope
    float slack[2] = {0, 0};  // what that hand's reach left loose
    float loose[2] = {0, 0};  // how far from taut it is now (metres)
    float pull[2] = {0, 0};   // how hard it pulled this step (m/s2)
    bool skimming = false;
    int id[2] = {0, 0};
    quest::Vec3 hand[2];
};

namespace swing_detail {
inline float dot(const quest::Vec3& a, const quest::Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline quest::Vec3 unit(const quest::Vec3& a) {
    const float l = quest::length(a);
    return l > 1e-5f ? a * (1.0f / l) : quest::Vec3{0, 0, 0};
}
inline bool finite(const quest::Vec3& a) { return std::isfinite(a.x + a.y + a.z); }
}  // namespace swing_detail

// `at`: the point of him the game moves. One step of the game (`dt` seconds), in pieces of 1/240 s at most.
inline void swing_step(SwingState& s, quest::Vec3 at, const SwingIn& in, const SwingTuning& t, float dt) {
    using namespace swing_detail;
    using quest::Vec3;
    s.pull[0] = s.pull[1] = 0;
    s.skimming = false;
    if (!(dt > 1e-5f) || !finite(at) || !finite(s.v)) {
        s.move = finite(s.v) ? s.v : Vec3{0, 0, 0};
        return;
    }
    dt = std::min(dt, 0.1f);
    Vec3 from[2], rate[2];
    for (int h = 0; h < 2; h++) {
        const RopeHold& r = in.hold[h];
        if (!r.on) {
            s.id[h] = 0;
            s.loose[h] = s.length[h] = s.slack[h] = 0;
            continue;
        }
        if (s.id[h] != r.id) {  // taken hold of: as long as it is now
            s.id[h] = r.id;
            s.hand[h] = r.hand;
            s.slack[h] = 0;
            s.length[h] = std::max(kRopeLeast, quest::length(r.anchor - at - r.hand));
        }
        from[h] = s.hand[h];
        Vec3 d = r.hand - s.hand[h];
        const float far = quest::length(d);
        if (far > kHandFastest * dt) d = d * (kHandFastest * dt / far);  // (a jump of the tracking pulls nobody across town)
        rate[h] = d * (1.0f / dt);
        s.hand[h] = r.hand;
        if (far > 0.5f) from[h] = r.hand - d;
    }
    const int n = std::clamp(static_cast<int>(std::ceil(dt * 240.0f)), 1, 24);
    const float st = dt / static_cast<float>(n);
    const Vec3 start = at;
    float height = in.height;
    bool hung = false;  // a web that sticks above him is in a hand
    for (int h = 0; h < 2; h++) hung = hung || (in.hold[h].on && dot(in.hold[h].anchor - at, in.up) > 1.0f);
    for (int i = 0; i < n; i++) {
        const float climb = dot(s.v, in.up);
        s.v = s.v - in.up * ((climb > 0 && hung ? t.rise : t.fall) * st);
        // the stick: across his way it turns him; along it, it helps only a slow swing
        const float speed = quest::length(s.v);
        s.v = s.v + in.steer * (t.steer * st);
        if (speed > 18.0f) {
            const float now = quest::length(s.v);
            if (now > speed && dot(in.steer, in.steer) > 1e-4f) s.v = s.v * (speed / now);
        }
        const float fast = quest::length(s.v);
        if (fast > t.most) s.v = s.v * (t.most / fast);
        // the street: the fall turned along it in good time
        const float down = -dot(s.v, in.up);
        if (hung && std::isfinite(height) && down > 0) {
            const float room = height - t.ground_clear;
            if (room <= down * down / (2.0f * t.ground_turn) + down * st) {
                const float keep = quest::length(s.v);
                const float less = room <= 0 ? down : std::min(down, std::max(t.ground_turn, down * down /
                                                                              (2.0f * std::max(room, 0.05f))) * st + t.fall * st);
                Vec3 level = s.v + in.up * down;
                const float lv = quest::length(level);
                const float left = down - less;
                const float want = std::sqrt(std::max(0.0f, keep * keep - left * left));
                if (lv > 0.5f) level = level * (want / lv);
                s.v = level - in.up * left;
                s.skimming = true;
            }
        }
        if (in.wall) {
            const float into = dot(s.v, in.wall_out);
            if (into < 0) s.v = s.v - in.wall_out * into;
        }
        at = at + s.v * st;
        if (std::isfinite(height)) height += dot(s.v, in.up) * st;
        const float u = static_cast<float>(i + 1) / static_cast<float>(n);
        for (int round = 0; round < 2; round++) {
            for (int h = 0; h < 2; h++) {
                const RopeHold& r = in.hold[h];
                if (!r.on) continue;
                const Vec3 hand = at + from[h] + rate[h] * (dt * u);
                const Vec3 d = r.anchor - hand;
                const float span = quest::length(d);
                if (!(span > 0.05f)) continue;
                const Vec3 way = d * (1.0f / span);
                const float reach = dot(rate[h], way);  // the hand along it: toward where it sticks, or drawn back
                if (round == 0) {
                    s.slack[h] = std::clamp(s.slack[h] + reach * st, 0.0f, kHandSlack);
                    s.length[h] = std::min(s.length[h], std::max(kRopeLeast, span + s.slack[h] + kRopeGive));
                }
                s.loose[h] = s.length[h] - span;
                if (s.loose[h] > 0) continue;
                at = at + way * std::min(-s.loose[h], (kHandFastest + t.most) * st);
                const float out = -dot(s.v + rate[h], way);
                if (out > 0) {
                    s.v = s.v + way * out;
                    s.pull[h] += out / dt;
                }
                s.loose[h] = 0;
            }
        }
    }
    s.move = (at - start) * (1.0f / dt);
    const float m = quest::length(s.move);
    if (!finite(s.move)) s.move = s.v;
    else if (m > t.most * 1.3f) s.move = s.move * (t.most * 1.3f / m);
}

// What the world did to the last step: he was to move at `asked`, he moved at `did` (m/s). A wall or a roof took a part:
// that part is gone from his speed too. Only when it lasts (3 steps): a step out of time is not a wall.
struct SwingBlock {
    int steps = 0;
    bool step(quest::Vec3& v, const quest::Vec3& asked, const quest::Vec3& did) {
        using namespace swing_detail;
        const float a = quest::length(asked), b = quest::length(did);
        if (!(a > 1.5f) || !finite(did)) return steps = 0, false;
        const bool blocked = b < 0.15f * a || dot(asked, did) < 0.95f * a * b;
        steps = blocked ? steps + 1 : 0;
        if (steps < 3) return false;
        const quest::Vec3 lost = unit(asked - did);
        const float into = dot(v, lost);
        if (into > 0) v = v - lost * into;
        return true;
    }
};

// A strong pull back along a web that holds (one a hand): web zip. `back` m/s of the hand along it, away from where it
// sticks, against the body. Returns the hand's speed the moment it is one, 0 otherwise.
struct Yank {
    float travel = 0, peak = 0;
    double since = -10, last = -10;
    void clear() { travel = peak = 0, since = -10; }
    float step(float back, double now, float dt) {
        if (!std::isfinite(back) || !(dt > 0) || dt > 0.1f) return clear(), 0.0f;
        if (back < 0.5f || now - since > kYankWithin) travel = peak = 0, since = now;
        if (back < 0.5f) return 0.0f;
        travel += back * dt;
        peak = std::max(peak, back);
        if (travel < kYankTravel || peak < kYankSpeed || now - last < kYankRest) return 0.0f;
        last = now;
        const float p = peak;
        clear();
        return p;
    }
};
inline float zip_speed(float yank) { return std::clamp(yank * kZipPerYank, kZipLeast, kZipMost); }

// Whether a hand is at a rope that runs from `low` (the hand that holds it) up to `end`: how far along it (metres from
// `low`), or -1. Not right at the other hand, not past the arms' reach.
constexpr float kTakeWithin = 0.20f;
inline float rope_at_hand(const quest::Vec3& hand, const quest::Vec3& low, const quest::Vec3& end) {
    using namespace swing_detail;
    const quest::Vec3 d = end - low;
    const float len = quest::length(d);
    if (!(len > 0.5f) || !finite(hand)) return -1;
    const quest::Vec3 way = d * (1.0f / len);
    const float along = dot(hand - low, way);
    if (along < 0.05f || along > std::min(1.6f, len)) return -1;
    return quest::length(hand - low - way * along) <= kTakeWithin ? along : -1.0f;
}

}  // namespace tvr
