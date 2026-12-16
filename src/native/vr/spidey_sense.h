// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR (0.6.4, session 23): the optional Spider-Sense (the owner: "an optional spidey-sense / slow-mo button
// with a cooldown, a proper spidey-sense sound when it's used, off by default, mapped so it conflicts with nothing").
//
// THE GESTURE (not a button: every button already has a job, and a stick click comes by accident when a stick is pushed
// hard in a fight): Peter's own pose. Two fingers to the temple: an OPEN hand (grip and trigger both let go) held at the
// side of the head, on its own side (the left hand at the left temple), its pointing ray up or in toward the head, still
// against the head, for 0.3 s. Why nothing else makes it: a punch is a fist (the grip held, always), a web shot or a
// swing holds the trigger, a palm counter is thrown out in front, a guard is in front of the face and points forward,
// the phone is behind the hip, the wrist map is in front of the eyes; and 0.3 s held still at the temple is no part of
// any swing or fight move. One use a touch (the hand must leave the temple before it can make another).
//
// WHAT IT DOES: the game's OWN slow motion (SetSlowMotion 0x330f70, the function its own spider-sense "FindEnemyBlur",
// its combat moments and its scripts call: the game clock's scale and its timer, ended by the game's own update), and
// the game's OWN spider-sense sound "ev_sfx_mc_spider_sense" (0x4ddf00, as the player update plays it), both called
// from a hook at the entry of the game's slow-motion update (0x331168), on the game's thread inside its step, the way
// the port already calls the game's camera build and target setter. Never over the game's own slow motion (a boss's,
// a script's, a combat moment's): it is asked again later. A tingle in both hands, strong at the start. A cooldown
// from its start; the gesture during it gives a soft double tap in that hand ("not ready"), and a faint tick in both
// hands says it is back.
//
// The gesture and its cooldown below are plain math (tests/spidey_test.cpp runs them on a PC); the game's side is
// spidey_sense.cpp.
#pragma once

#include <algorithm>
#include <cmath>

#include "rig.h"

namespace tvr {

// ---------------------------------------------------------------------------------------------------------------
// The tuning (the slow motion's strength and length are the port's; the game's own spider-sense is 10% for 1.5 s:
// MCCombatSettings.xml FindEnemyBlur, with a full-screen radial blur and a camera move the port leaves out in VR)

inline constexpr int kSenseFactor = 25;          // the game's speed in the slow motion, percent (SetSlowMotion's r0)
inline constexpr int kSenseMs = 3000;            // its length in real time (the game's timer counts real ms)
inline constexpr int kSenseRampFactor = 55;      // the last part eases back toward full speed ...
inline constexpr int kSenseRampMs = 450;         // ... over the last this many ms (then the game ends it: 100%)
inline constexpr float kSenseHoldSeconds = 0.30f;   // the hand held at the temple this long
inline constexpr float kSenseRearmSeconds = 0.15f;  // ... and away from it this long before another use

// The temple's zone, in the head's own axes (OpenXR view: +x right, +y up, -z ahead; metres from the eyes' centre): where
// the controller's grip is when two fingers touch the temple, with the headset on.
inline constexpr float kTempleSideMin = 0.05f, kTempleSideMax = 0.22f;  // out to the hand's own side
inline constexpr float kTempleDownMax = 0.10f, kTempleUpMax = 0.13f;    // below / above the eyes
inline constexpr float kTempleAheadMax = 0.07f, kTempleBehindMax = 0.15f;
inline constexpr float kTemplePointMin = 0.25f;    // the pointing ray up or in: dir.y + 0.7 * inward above this
inline constexpr float kTempleOpenMax = 0.35f;     // grip and trigger both under this (an open hand)
inline constexpr float kTempleStillMax = 0.60f;    // m/s against the head (a hand passing by is no touch)

// One hand this frame, in tracking space (fi.hand_grip / fi.hand_aim, fi.controls).
struct SenseHand {
    bool valid = false;
    quest::Vec3 grip_pos;     // the controller's grip position
    quest::Quat aim_rot;      // the aim pose's turn (its -z is where the hand points)
    float grip = 0, trigger = 0;
};

struct SenseInput {
    double now = 0;
    bool enabled = false;       // the option (spidey_sense)
    float cooldown = 20.0f;     // seconds (spidey_sense_cooldown)
    bool play = false;          // 3D play in the headset: no menu, phone, VR options or cutscene
    bool head_valid = false;
    quest::Pose head;
    SenseHand hand[2];          // 0 left, 1 right
};

// Where a hand is against the head (for the zone test and the log).
struct TempleRead {
    bool in_zone = false;   // place, pointing and an open hand
    float side = 0, up = 0, behind = 0, point = 0;
};

inline TempleRead temple_read(const quest::Pose& head, const SenseHand& h, int hand) {
    TempleRead r;
    if (!h.valid) return r;
    const quest::Quat inv = quest::conjugate(head.orientation);
    const quest::Vec3 p = quest::rotate(inv, h.grip_pos - head.position);
    const float own = hand == 0 ? -1.0f : 1.0f;  // the left hand on the left (-x)
    r.side = p.x * own;
    r.up = p.y;
    r.behind = p.z;
    const quest::Vec3 d = quest::rotate(inv, quest::rotate(h.aim_rot, quest::Vec3{0, 0, -1}));
    r.point = d.y + 0.7f * (-own * d.x);  // up, or in toward the head
    const bool place = r.side >= kTempleSideMin && r.side <= kTempleSideMax && r.up >= -kTempleDownMax &&
                       r.up <= kTempleUpMax && r.behind >= -kTempleAheadMax && r.behind <= kTempleBehindMax;
    const bool open = h.grip < kTempleOpenMax && h.trigger < kTempleOpenMax;
    r.in_zone = place && open && r.point > kTemplePointMin;
    return r;
}

// What the gesture asks this frame.
struct SenseAsk {
    bool fire = false;          // start the slow motion now
    int hand = -1;              // the hand that made the gesture (fire, not_ready, touched)
    bool not_ready = false;     // made during the cooldown (or while the game's own slow motion runs)
    bool touched = false;       // a hand just came to the temple in the pose (a light tick)
    bool back = false;          // the cooldown just ended (after a use)
    float left = 0;             // with not_ready: seconds of the cooldown left
};

// The gesture and the cooldown.
class SpideyGesture {
public:
    SenseAsk update(const SenseInput& in) {
        SenseAsk ask;
        const double dt = m_last >= 0 ? std::clamp(in.now - m_last, 0.0, 0.25) : 0.0;
        m_last = in.now;
        if (m_used && !m_back_told && in.now >= m_ready_at) {
            m_back_told = true;
            ask.back = in.enabled && in.play;
        }
        const bool live = in.enabled && in.play && in.head_valid;
        for (int h = 0; h < 2; h++) {
            HandState& s = m_hand[h];
            TempleRead r = live ? temple_read(in.head, in.hand[h], h) : TempleRead{};
            // still against the head: the hand's place in the head's axes from the last frame
            const quest::Vec3 rel{r.side, r.up, r.behind};
            float speed = 0;
            if (s.was_valid && dt > 1e-4 && r.in_zone) speed = quest::length(rel - s.rel) / static_cast<float>(dt);
            s.speed = s.speed * 0.6f + speed * 0.4f;  // a little smoothing (tracking jitter near the head)
            s.rel = rel;
            s.was_valid = live && in.hand[h].valid;
            if (r.in_zone && s.speed > kTempleStillMax) r.in_zone = false;
            if (r.in_zone) {
                if (s.held < 0) {
                    s.held = 0;
                    if (s.armed && !ask.touched) ask.touched = true, ask.hand = h;
                } else {
                    s.held += static_cast<float>(dt);
                }
                s.away = 0;
                if (s.armed && s.held >= kSenseHoldSeconds) {
                    s.armed = false;  // one use a touch
                    ask.hand = h;
                    ask.touched = false;
                    if (in.now >= m_ready_at && !m_busy) {
                        ask.fire = true;
                    } else {
                        ask.not_ready = true;
                        ask.left = static_cast<float>(std::max(0.0, m_ready_at - in.now));
                    }
                    break;
                }
            } else {
                s.held = -1;
                s.away += static_cast<float>(dt);
                if (s.away >= kSenseRearmSeconds || !live) s.armed = true;
            }
        }
        if (ask.fire) m_busy = true;  // until started() or refused()
        return ask;
    }
    // The game started the slow motion (the hook): the cooldown runs from now.
    void started(double now, float cooldown) {
        m_busy = false;
        m_used = true;
        m_back_told = false;
        m_ready_at = now + std::max(0.0f, cooldown);
    }
    // The game did not (its own slow motion was on, or the call was not made): no cooldown taken.
    void refused() { m_busy = false; }
    bool busy() const { return m_busy; }
    double ready_at() const { return m_ready_at; }
    float held(int h) const { return m_hand[h].held; }

private:
    struct HandState {
        float held = -1;      // seconds at the temple in the pose (-1 not there)
        float away = 1;       // seconds away from it
        bool armed = true;    // may fire (it left the temple since its last use)
        bool was_valid = false;
        quest::Vec3 rel;
        float speed = 0;
    };
    HandState m_hand[2];
    double m_last = -1;
    double m_ready_at = -1e9;
    bool m_busy = false;
    bool m_used = false;
    bool m_back_told = true;
};

// ---------------------------------------------------------------------------------------------------------------
// The feel: what each hand feels `t` seconds after the event (0 when it is over).

// The slow motion's start: a jolt in both hands, then a tingle that crawls from one hand to the other and fades.
inline float sense_tingle(float t, int hand) {
    if (t < 0) return 0;
    if (t < 0.12f) return 1.0f;
    const float u = t - 0.12f;
    if (u > 1.6f) return 0;
    const float base = 0.60f * std::exp(-u / 0.7f);
    const int phase = static_cast<int>(u * 16.0f) + hand;  // 8 pulses a second, the hands half a pulse apart
    return base * (phase % 2 == 0 ? 1.0f : 0.35f);
}
// Not ready (or the game's own slow motion on): two soft taps in the hand that asked.
inline float sense_not_ready(float t) {
    if (t < 0) return 0;
    if (t < 0.04f || (t >= 0.10f && t < 0.14f)) return 0.22f;
    return 0;
}
// The hand came to the temple: a faint tick (it is being read).
inline float sense_touch(float t) { return t >= 0 && t < 0.03f ? 0.12f : 0.0f; }
// The cooldown is over: a faint tick in both hands.
inline float sense_back(float t) { return t >= 0 && t < 0.05f ? 0.15f : 0.0f; }

}  // namespace tvr

#ifdef __ANDROID__
#include "core/host.h"
#include "xr.h"

namespace tvr {

// What the VR frame does with this frame of it.
struct SpideyFrame {
    float amp[2] = {0, 0};  // what each hand feels now (0 nothing)
    bool hint = false;      // time for its hint (the option on, some play seen)
    bool started = false;   // the slow motion just began ...
    bool silent = false;    // ... and the game's own sound did not play: the port's is wanted
};

// Once a frame, BEFORE the game's step (the game's thread): reads the gesture, asks the hook for the slow motion,
// takes what the hook did in the last step (the log, the cooldown, the feel). `play`: 3D play in the headset with
// nothing in front of it (menus, phone, VR options, cutscene).
SpideyFrame spidey_sense_frame(const quest::FrameInfo& fi, bool enabled, float cooldown, bool play, double now);

// The hook at the game's slow-motion update (0x331168; game_events.cpp's list).
bool spidey_slowmo_hook(Cpu& cpu);

// One of the game's own sounds (its event's name, a literal), not placed, at the game's next step, as the game plays
// them: "ev_mc_web_shot" for a web the port shoots. Nothing while the game has no sound yet.
void game_sound(const char* event);

// The game clock's speed now (1 normal; the slow motion's, whoever started it); 1 when unreadable.
float spidey_game_time_scale();

struct SpideyStats {
    long asked = 0, started = 0, refused = 0, not_ready = 0;  // uses asked, begun, refused (the game's own slow motion)
    long sounds = 0;      // the game's sounds played for the port
    long hook_runs = 0;
};
SpideyStats spidey_stats();  // since the last call (the 10 s log)

}  // namespace tvr
#endif
