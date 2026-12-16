// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: what Spider-Man is doing (from the game's own state machine), how fast he fell, where the player's
// chest faces, and how strong what he touches and lands on is felt. 0.6.1. No game memory and no GL here: vr/player.cpp
// reads the machine, vr/tasm2vr.cpp feeds these once a step (ChestYaw once a 3D frame); tests/body_state_test.cpp runs
// them on the PC (tools/test_body.py).
#pragma once

#include <algorithm>
#include <cmath>

namespace tvr {

// What he is doing. The numbers are skin_ik's Targets.body_state.
enum Move {
    kMoveUnknown = -1,  // no player, a failed read, or a state that says nothing (see move_of_type)
    kMoveStanding = 0,
    kMoveRunning = 1,
    kMoveAir = 2,       // a jump, a fall, a dive, let go of a web, an air blow
    kMoveWall = 3,      // on a wall, or on his way onto or off one
    kMoveSwinging = 4,  // a web swing that holds him (its start and the swing itself)
};

// The game's state types (the dword before each state's name in automat.pak: MC.graphml, MCCombat.graphml,
// MCPassive.graphml, MC_BossFight_Electri.graphml). The code compares the same numbers: 13..16 is its "on the ground"
// (0x308a84..0x308acc), 32/17/19/20/21 its "in the air" (0x283918..0x283960), 26..29 its walls (0x4506b4..), 17 the
// swing's start (0x2f4048). The ones that say nothing about where he is (1 a passing state or a check between two
// others, 18 a web that found no hold, 22 facing a dock point, 36 and 37 a launch aimed, 39 shots, 49 dodges, 50 hurt,
// 51 and 52 going at an enemy, each both on the ground and in the air) are kMoveUnknown: MoveTracker keeps the last.
inline Move move_of_type(int type) {
    switch (type) {
        case 13: case 14: case 16: case 24:           // Idle, RunBrake, Turning, StayOnDockPoint
        case 35:                                      // DragTreasureBox
        case 40: case 41: case 43: case 45: case 53:  // ground blows, MCCombatIdle, MCPunishState
            return kMoveStanding;
        case 15: case 33: case 46: case 47:           // Run, RunStunt, MCCombatMove, MCWindRun
            return kMoveRunning;
        case 17: case 19:                             // StartSwing, Swing
            return kMoveSwinging;
        case 20: case 21: case 23: case 25:           // swing-outs, StraightUp, Move/CrossOverDockPoint
        case 32: case 34: case 38: case 44: case 61:  // jumps, falls and dives, WebDrag, LaunchOnAir, air blows, MCFalling
            return kMoveAir;
        case 26: case 27: case 28: case 29: case 30: case 31:  // OnWall, OnWallTurn, climbs and runs off it, OnWallJump,
            return kMoveWall;                                  // turning his back to it, AirToWall
        default:
            return kMoveUnknown;
    }
}

// The old guess (0.6.0), for when the machine cannot be read: his speeds (m/s), how far his head over his model's root
// leans off the world's up, whether the player holds a swing.
inline Move move_guess(float hspeed, float vspeed, float tilt_deg, bool swinging, bool tilt_known) {
    if (tilt_known && tilt_deg > 50.0f) return kMoveWall;
    if (swinging) return kMoveSwinging;
    if (std::fabs(vspeed) > 1.5f) return kMoveAir;
    if (hspeed > 1.2f) return kMoveRunning;
    return kMoveStanding;
}

// The state as the port uses it: the game's, steadied. A state that says nothing keeps the game's last word for
// kPassing seconds (the last word, not the settled one: a jump of one step followed by "the web found no hold" is still
// the air), then the guess takes over until the game says again; a failed read is the guess at once. The game's states
// count after kSettle (a state of one step never shows), a guessed one after kGuessSettle as in 0.6.0.
struct MoveTracker {
    static constexpr double kPassing = 0.8, kSettle = 0.06, kGuessSettle = 0.25;
    Move now_ = kMoveUnknown;   // settled
    Move next_ = kMoveUnknown;  // the one waiting to settle, and since when
    Move said_ = kMoveUnknown;  // the game's last word, and when (known_at_)
    double since_ = 0;
    double known_at_ = -100;    // the game last said where he is
    bool from_game = false;     // the settled one is the game's word (or kept from it), not the guess

    // `type` the innermost state's type (-1: not read), `guess` kMoveUnknown where there is none either.
    Move step(int type, Move guess, double now) {
        Move want = move_of_type(type);
        bool game = want != kMoveUnknown;
        // braking and turning round at a run are still the run's (Idle follows when he stops)
        if ((type == 14 || type == 16) && (now_ == kMoveRunning || said_ == kMoveRunning)) want = kMoveRunning;
        if (game) {
            known_at_ = now;
            said_ = want;
        } else if (type >= 0 && said_ != kMoveUnknown && now - known_at_ < kPassing) {
            want = said_;
            game = true;
        } else {
            want = guess;
        }
        if (want == kMoveUnknown) {  // nothing to go by
            now_ = next_ = kMoveUnknown;
            from_game = false;
            return now_;
        }
        if (want != next_) {
            next_ = want;
            since_ = now;
        }
        if (now_ == kMoveUnknown || now - since_ >= (game ? kSettle : kGuessSettle)) {
            now_ = next_;
            from_game = game;
        }
        return now_;
    }
};

// How fast he was falling just before now: the most in the last 0.35 s, so the landing's own step (he has stopped by
// then) still knows it. Fed his height each step.
struct FallMeter {
    float peak = 0;  // m/s down, 0 or more
    double at = -100;
    float speed = 0;  // m/s up, smoothed a little (a step's time is not exact)
    float last = 0;
    double last_t = -100;
    void step(float height_m, double now) {
        const double dt = now - last_t;
        if (std::isfinite(height_m) && dt > 1e-3 && dt < 0.5) {
            const float v = (height_m - last) / static_cast<float>(dt);
            if (std::fabs(v) < 90.0f) speed += (v - speed) * std::min(1.0f, static_cast<float>(dt) / 0.05f);
        } else if (dt > 1e-3) {
            speed = 0;
        }
        if (!std::isfinite(height_m)) return;
        if (dt > 1e-3) {
            last = height_m;
            last_t = now;
        }
        if (-speed >= peak || now - at > 0.35) {
            peak = std::max(0.0f, -speed);
            at = now;
        }
    }
};

// The way a head faces on the floor (radians, the tracking's yaw: to the left positive, 0 along -Z, as tracking_yaw),
// from its forward and up (tracking axes: x right, y up, z back; unit): its pitch taken out about its own right, so a
// head looking straight down or up still says where it faces (its forward alone says nothing there and spins).
inline float level_yaw(const float f[3], const float u[3]) {
    const float s = std::clamp(f[1], -1.0f, 1.0f), c = std::sqrt(std::max(0.0f, 1.0f - s * s));
    const float hx = f[0] * c - u[0] * s, hz = f[2] * c - u[2] * s;
    return std::atan2(-hx, -hz);
}

// ---- how strong things are felt (0..1, before the player's own strength setting; a blow is 0.85 to 1)

// A hand held `depth` metres inside a surface (how far the world keeps his hand from the player's): nothing for a hand
// that only rests on it (the tick as it met it is all), then stronger the harder it is pushed. 2 cm 0.15, 5 cm 0.30,
// 10 cm 0.56, 14 cm and more 0.75. (0.6.0's log: 6 cm on average while touching, 15 to 18 at most.)
inline float touch_strength(float depth) {
    if (!(depth > 0.006f)) return 0.0f;
    return 0.08f + 0.67f * std::clamp((depth - 0.006f) / 0.134f, 0.0f, 1.0f);
}

struct Feel3 {
    float amp = 0, hold = 0, fade = 0;
};
// His feet meeting the ground at `speed` m/s (below 0: not known). A hop is a tap, a dive's end shakes both hands.
inline Feel3 landing_feel(float speed) {
    if (!(speed >= 0)) return {0.45f, 0.04f, 0.10f};
    const float x = std::clamp((speed - 2.0f) / 20.0f, 0.0f, 1.0f);
    return {0.22f + 0.63f * x, 0.03f + 0.07f * x, 0.08f + 0.20f * x};
}

// Which way the player's chest faces (radians, in the tracking's own yaw; to the left positive): his headset's yaw is
// his head's, and he can look over his shoulder. The chest comes along when the head is more than 35 degrees off it,
// and slowly otherwise toward between the head and the hands (they hang and reach ahead of the chest).
struct ChestYaw {
    static constexpr float kNeck = 35.0f * 0.0174532925f, kSlow = 0.9f;  // the neck's own turn; seconds
    bool known = false;
    float yaw = 0;
    static float wrap(float a) { return std::remainder(a, 6.28318531f); }
    void reset() { known = false; }
    // `hands_x`, `hands_z`: the middle of both hands from the head on the floor (tracking: x right, z back), metres;
    // (0, 0) when one of them is not tracked.
    float step(float head_yaw, float hands_x, float hands_z, float dt) {
        if (!std::isfinite(head_yaw)) return yaw;
        if (!known) {
            known = true;
            yaw = wrap(head_yaw);
            return yaw;
        }
        // the aim: the head's way and the hands', the hands counting as they are out from the body
        float fx = -std::sin(head_yaw), fz = -std::cos(head_yaw);
        const float far = std::sqrt(hands_x * hands_x + hands_z * hands_z);
        if (std::isfinite(far) && far > 0.1f) {
            const float w = std::min(1.0f, (far - 0.1f) / 0.25f) / far;
            // hands behind the head's way say nothing (held at the back, or passing)
            if (hands_x * fx + hands_z * fz > 0) fx += hands_x * w, fz += hands_z * w;
        }
        const float aim = std::atan2(-fx, -fz);
        yaw += wrap(aim - yaw) * (1.0f - std::exp(-std::max(0.0f, dt) / kSlow));
        const float off = wrap(head_yaw - yaw);
        if (off > kNeck) yaw += off - kNeck;
        else if (off < -kNeck) yaw += off + kNeck;
        yaw = wrap(yaw);
        return yaw;
    }
};

}  // namespace tvr
