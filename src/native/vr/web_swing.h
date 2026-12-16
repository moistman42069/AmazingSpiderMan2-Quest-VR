// SPDX-License-Identifier: GPL-3.0-or-later
// 0.6.4 Physics swinging (option swing_style 0, the default; the owner's 0.6.3 test: "shooting a web must not auto-jump:
// shoot a web, then pull to enter the swing"): the port's own web from the hand that shot it. It flies out along the
// hand at 110 m/s, holds where the scene's depth shows a surface along it within the game's own reach (SilkPredLen
// 4000 units = 40 m) or, with web_attach "Anywhere", in the air at that reach (as the game: the sky included); with
// "Buildings only" a web that meets nothing falls away. Held, it is a rope: slack while the hand is nearer than its
// length, taut once he swings on it. The pull that starts the swing is motion.cpp's (MotionEvents.web_pulled); the
// swing itself is the game's own pendulum, about this web's end (game_events.h set_swing_anchor: the game's hold point).
// What the references gave (the owner's): SpidyVR (air anchors at most reach, a rope that only pulls, a yank of the hand
// starts it), the openRAC port's fling (a hard yank along the swing), the GameCube Spider-Man 2 VR's web-swing.lua (the
// rope taken in by the hand's pull, never written to the game mid-swing; its feel_tension: web_strand.h WebTension).
// Pure functions (tests/web_test.cpp); tasm2vr.cpp drives it: the room (tracking, metres, +y up) as it lies now.
#pragma once
#include <algorithm>
#include <cmath>

#include "vr/web_strand.h"
#include "xr.h"

namespace tvr {

constexpr float kWebSpeed = 110.0f;   // m/s out of the wrist (0.6.3's strand)
constexpr float kWebReach = 40.0f;    // metres: the game's own swing reach (MCSettings SilkPredLen 4000 units)
constexpr float kWebNearest = 1.5f;   // a surface nearer than this along the shot is the hand's own wall: not held
constexpr float kAirLeastUp = 0.26f;  // a web held in the air is at least this steep (sin 15 degrees): a swing hangs
constexpr float kWebFallSeconds = 0.35f;  // a web let go or missed drops away this long
constexpr float kAnchorLeastAbove = 2.5f;  // the game's swing is given the anchor only this far above him at least ...
constexpr float kAnchorNearest = 3.0f;     // ... this far from him at least ...
constexpr float kAnchorFarthest = 45.0f;   // ... and no farther (the game's own reach, and a little)

enum class RopeState : int { kNone = 0, kFlying = 1, kHeld = 2, kSwinging = 3, kFalling = 4 };

// The scene's depth along a shot (Overlay::web_answer): how many of its points the picture had, and the first surface
// met (metres along the shot from where it left the hand).
struct RayAnswer {
    int seen = 0;
    bool hit = false;
    float dist = 0;
    float lo = 0, hi = 0;  // hit: the stretch it lies in (the asked points before and after it)
};

// A shot's way for a web held in the air: its heading kept, lifted to kAirLeastUp at least.
inline quest::Vec3 air_dir(quest::Vec3 d) {
    const float l = quest::length(d);
    if (!(l > 1e-4f) || !std::isfinite(l)) return quest::Vec3{0, kAirLeastUp, -std::sqrt(1 - kAirLeastUp * kAirLeastUp)};
    d = d * (1.0f / l);
    if (d.y >= kAirLeastUp) return d;
    float fx = d.x, fz = d.z;
    const float fl = std::sqrt(fx * fx + fz * fz);
    if (fl < 1e-4f) fx = 0, fz = -1;  // (straight down: ahead)
    else fx /= fl, fz /= fl;
    const float flat = std::sqrt(1 - kAirLeastUp * kAirLeastUp);
    return quest::Vec3{fx * flat, kAirLeastUp, fz * flat};
}

// Where a shot holds: on the surface the depth met, or (Anywhere, attach 0) in the air at the reach along air_dir;
// with Buildings only (attach 1) nowhere unless a surface was met. `answered`: the depth has spoken (false: it never
// will, e.g. the shot went out of every picture: Anywhere holds in the air, Buildings only does not).
struct WebHold {
    bool holds = false;
    bool surface = false;
    float dist = 0;
    quest::Vec3 dir;
};
inline WebHold web_hold(quest::Vec3 dir, const RayAnswer& a, bool answered, int attach) {
    WebHold w;
    w.dir = dir;
    if (answered && a.hit && std::isfinite(a.dist) && a.dist >= kWebNearest && a.dist <= kWebReach) {
        w.holds = w.surface = true;
        w.dist = a.dist;
        return w;
    }
    if (attach == 1) return w;
    w.holds = true;
    w.dir = air_dir(dir);
    w.dist = kWebReach;
    return w;
}

// The sag of a rope `length` long between two points `span` apart (a parabola's: its arc is span + 8 s^2 / 3 span),
// never more than a third of the span.
inline float rope_sag(float length, float span) {
    if (!(span > 1e-3f) || !(length > span) || !std::isfinite(length)) return 0.0f;
    return std::min(std::sqrt(3.0f * span * (length - span) / 8.0f), span / 3.0f);
}

// What happened to a web this frame.
struct RopeEvents {
    bool caught = false;   // it reached where it holds
    bool missed = false;   // Buildings only: it met nothing and falls away
};

class WebRope {
public:
    RopeState state = RopeState::kNone;
    quest::Vec3 origin;    // where it left the wrist (the room as it lies now: place() carries it)
    quest::Vec3 dir;       // its way (unit)
    float target = kWebReach;  // metres along `dir` to where it holds
    bool decided = false;  // the depth has spoken (or the web reached its reach first)
    bool holds = false;    // ... and it holds (a surface, or the air)
    bool surface = false;
    int attach = 0;        // web_attach
    float length = 0;      // held: the rope's length (as long as it was at the catch; paid out, never taken in by
                           // the hand coming nearer, which leaves it slack; taut once he swings)
    double shot_at = -10, held_at = -10, gone_at = -10;
    float span_at_catch = 0;

    bool live() const { return state == RopeState::kFlying || state == RopeState::kHeld || state == RopeState::kSwinging; }
    bool holding() const { return state == RopeState::kHeld || state == RopeState::kSwinging; }
    quest::Vec3 end() const { return origin + dir * target; }
    float flown(double now) const {
        return std::max(0.0f, static_cast<float>((now - shot_at) * kWebSpeed));
    }

    void shoot(quest::Vec3 from, quest::Vec3 way, int attach_mode, double now) {
        *this = WebRope{};
        const float l = quest::length(way);
        state = RopeState::kFlying;
        origin = from;
        dir = l > 1e-4f && std::isfinite(l) ? way * (1.0f / l) : quest::Vec3{0, 0, -1};
        attach = attach_mode;
        target = kWebReach;
        shot_at = now;
    }
    // The room moved past the web (his body carried through the world): where its start and way lie now.
    void place(quest::Vec3 from, quest::Vec3 way) {
        const float l = quest::length(way);
        if (!(l > 1e-4f) || !std::isfinite(l) || !std::isfinite(from.x + from.y + from.z)) return;
        origin = from;
        dir = way * (1.0f / l);
    }
    // The depth's word along the shot (once; later words are ignored).
    void answer(const RayAnswer& a) {
        if (state != RopeState::kFlying || decided) return;
        const WebHold w = web_hold(dir, a, true, attach);
        decided = true;
        holds = w.holds;
        surface = w.surface;
        if (w.holds) {
            dir = w.dir;
            target = w.dist;
        }
    }
    // A frame: `shooter` the wrist now (room).
    RopeEvents step(quest::Vec3 shooter, double now) {
        RopeEvents ev;
        if (state == RopeState::kFlying) {
            const float out = flown(now);
            if (!decided && out >= kWebReach) {  // the depth never spoke: Anywhere holds in the air, Buildings only not
                const WebHold w = web_hold(dir, RayAnswer{}, false, attach);
                decided = true;
                holds = w.holds;
                surface = false;
                if (w.holds) dir = w.dir, target = w.dist;
            }
            if (decided && holds && out >= target) {
                state = RopeState::kHeld;
                held_at = now;
                length = span_at_catch = quest::length(end() - shooter);
                ev.caught = true;
            } else if (decided && !holds && out >= kWebReach) {
                state = RopeState::kFalling;
                gone_at = now;
                ev.missed = true;
            }
        } else if (state == RopeState::kHeld) {
            length = std::max(length, quest::length(end() - shooter));  // paid out as the hand goes further
        } else if (state == RopeState::kSwinging) {
            length = quest::length(end() - shooter);  // taut: the game holds him on it
        } else if (state == RopeState::kFalling && now - gone_at > kWebFallSeconds) {
            state = RopeState::kNone;
        }
        return ev;
    }
    // The pull: he swings on it now (taut).
    void swing() {
        if (state == RopeState::kHeld) state = RopeState::kSwinging;
    }
    // Let go (the trigger, a fight, a menu, the swing passed to the other hand): it drops away.
    void let_go(double now) {
        if (state == RopeState::kNone || state == RopeState::kFalling) return;
        if (state == RopeState::kFlying) target = std::min(target, flown(now));  // (cut where its tip is)
        state = RopeState::kFalling;
        gone_at = now;
    }
    // The strand to draw from the wrist `shooter` now (web_strand.h build_strand).
    WebStrand strand(quest::Vec3 shooter, double now) const {
        WebStrand s;
        if (state == RopeState::kNone) return s;
        s.from = shooter;
        s.on = true;
        if (state == RopeState::kFlying) {
            const float out = std::min(flown(now), state == RopeState::kFlying && decided ? target : kWebReach);
            s.to = origin + dir * out;
            s.slack = 0.015f * out;  // flying, it hangs a little behind its tip
        } else if (state == RopeState::kFalling) {
            const float t = static_cast<float>(now - gone_at);
            const float drop = 0.5f * 9.81f * t * t;
            s.to = end() - quest::Vec3{0, drop, 0};
            const float span = quest::length(s.to - shooter);
            s.slack = std::min(0.05f * span + 2.0f * drop, span / 3.0f);
            s.alpha = std::clamp(1.0f - t / kWebFallSeconds, 0.0f, 1.0f);
        } else {
            s.to = end();
            s.slack = state == RopeState::kSwinging ? 0.0f : rope_sag(length, quest::length(s.to - shooter));
        }
        const float len = quest::length(s.to - shooter);
        s.on = std::isfinite(len) && len > 0.05f && s.alpha > 0.01f;
        return s;
    }
};

// Whether the game's swing may take the web's end as its hold point (game_events.h set_swing_anchor): world points
// in game units, `up_axis` / `up_sign` the world's up, `per_metre` units in a metre. Above him by kAnchorLeastAbove at
// least (a swing hangs: an anchor below him is the game's own pick), kAnchorNearest..kAnchorFarthest from him, finite.
inline bool anchor_for_game(const float anchor[3], const float player[3], int up_axis, float up_sign, float per_metre) {
    if (up_axis < 0 || up_axis > 2 || !(per_metre > 1e-3f) || !std::isfinite(per_metre)) return false;
    float d2 = 0;
    for (int i = 0; i < 3; i++) {
        if (!std::isfinite(anchor[i]) || !std::isfinite(player[i]) || std::fabs(anchor[i]) > 1e7f) return false;
        const float d = (anchor[i] - player[i]) / per_metre;
        d2 += d * d;
    }
    const float above = (anchor[up_axis] - player[up_axis]) * up_sign / per_metre;
    const float dist = std::sqrt(d2);
    return above >= kAnchorLeastAbove && dist >= kAnchorNearest && dist <= kAnchorFarthest;
}

// Taking the rope in while he swings on it (option swing_reel): the game's own swing pulls him toward its pivot, its
// speed capped and the way there checked for walls, while he is farther from it than its rope's length: a length made a
// little shorter each update is a rope being reeled in (game_events.h set_swing_reel). The player's haul on the web
// (their hand drawn back along it) takes it in kReelPerHaul times as fast, kReelMost m/s at most; a swing begun near the
// ground on a rope longer than its anchor is high takes it in by itself until it clears the ground (never under
// kReelLeastShare of what it was): real web-shooters reel. Never longer, never under kReelShortest.
constexpr float kReelHaulFrom = 0.35f;   // m/s of the hand along the web: less is no haul
constexpr float kReelPerHaul = 8.0f;
constexpr float kReelMost = 12.0f;
constexpr float kReelShortest = 4.0f;    // metres
constexpr float kReelClear = 2.5f;       // metres left under him at the bottom of the arc
constexpr float kReelLeastShare = 0.6f;
constexpr float kReelClearSpeed = 8.0f;
struct Reel {
    float rate = 0;       // m/s (0: the rope stays as it is)
    float least = 0;      // metres: no shorter than this
};
// `haul` m/s; `rope` the length when the swing began; `above_ground` the anchor's height over the ground he swung from
// (not finite: he did not begin near it).
inline Reel swing_reel(float haul, float rope, float above_ground) {
    Reel r;
    if (!std::isfinite(rope) || !(rope > 0)) return r;
    if (std::isfinite(haul) && haul > kReelHaulFrom) {
        r.rate = std::min(kReelMost, kReelPerHaul * haul);
        r.least = kReelShortest;
        return r;
    }
    if (!std::isfinite(above_ground)) return r;
    const float clear = std::max({kReelShortest, above_ground - kReelClear, kReelLeastShare * rope});
    if (clear < rope) {
        r.rate = kReelClearSpeed;
        r.least = clear;
    }
    return r;
}

}  // namespace tvr
