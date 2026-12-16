// SPDX-License-Identifier: GPL-3.0-or-later
#include "vr/motion.h"

#include <algorithm>
#include <cmath>

#include "core/log.h"

namespace tvr {
namespace {

using quest::Vec3;

constexpr double kPress = 0.09;  // a tapped button stays down this long (the game reads its events once a frame)

// The blows, as the Arkham Shadow-style motion combat of the owner's Arkham Knight VR tunes them
// (refs/Batman-Arkham-Knight-VR: docs/MOTION_COMBAT.md, install/files/akvr_combat_tuning.json):
//  - a stroke's travel builds only while the hand moves at 0.8 m/s or more and not back towards the body; a punch needs
//    0.15 m of it and the punch speed (2.0 m/s by default) at its peak: a jab, a hook or an uppercut, never the arm
//    pulled back, a hand shaken or a fist raised to guard;
//  - the blow lands (the game's attack pressed, the throw felt) when the fist stops: its speed falls to 55 % of the
//    stroke's peak, or 0.12 s after it counted, so the game's punch starts as the player's ends;
//  - one hand at most every 0.25 s, any two 0.12 s apart (two hands alternating mash the game's QTEs);
//  - 0.6.3: up or down, a blow ends out in front of him (a fist raised to guard or an arm dropped to the side is none),
//    and the hand's way back from a blow is none either.
constexpr float kStrokeSpeed = 0.8f;
constexpr float kPunchTravel = 0.15f;
constexpr float kContactRatio = 0.55f;
constexpr double kContactMax = 0.12;
constexpr double kHandCooldown = 0.25;
constexpr double kPunchSpacing = 0.12;
constexpr float kInwardShare = 0.65f;   // more of the speed than this towards the body: a pull back, not a blow
constexpr float kPushSpeed = 1.8f;      // the palm push (a counter, in a fight)
constexpr float kPushTravel = 0.22f;
constexpr float kUpDownShare = 0.80f;   // a stroke this much up or down ...
constexpr float kUpDownAhead = 0.24f;   // ... lands only this far ahead of the neck
constexpr double kReturnTime = 0.45;    // the way back from a blow
constexpr double kOpenedAfter = 0.35;   // a fist just opened pushes nothing
constexpr double kQuietAfter = 0.35;    // after a swing, a wall, the air
constexpr double kClickHold = 0.20;     // a stick's click, held alone
// A hand that moves more than this in one frame, faster than any arm, was lost and found again by the tracking: it starts
// afresh there, never a blow. (Until 0.6.3 the distance alone: at 36 frames a second a blow of 5.4 m/s was thrown away.)
constexpr float kJumpMetres = 0.15f;
constexpr float kJumpSpeed = 12.0f;
// The line for the game's target (MotionEvents.aim): a fist whose stroke has gone 6 cm at 1.4 m/s or more, going out
// from the neck, is on its way out (the punch itself counts at 15 cm and 2.0 m/s); the line is kept 0.3 s after the
// stroke, so the game's attack, which begins a step or two after X, still finds it.
constexpr float kAimTravel = 0.06f;
constexpr float kAimSpeed = 1.4f;
constexpr double kAimHold = 0.30;
// The web shot's hand aims while it points no steeper down than 37 degrees.
constexpr float kWebMinUp = -0.6f;
// The web shot ends its line on the game's target when its animation event comes ("combatshootl/r", a few steps after
// B: report_combat.md session 13 part 2), so a web hand's line is kept this long after its thwip, and after the B
// button (the line of the hand that holds it: the right, the left for the left-handed).
constexpr double kWebShotHold = 0.40;
// Dodges by the NECK's speed (quest::neck_of: it stays put when the head turns or nods; the eyes, 19 cm from it, move
// at 1.1 m/s in a quick 6 rad/s glance, which the eyes' speed took for a lean): sideways 1.10 m/s, down 1.05 m/s (the
// neck moves 0.85 of the eyes' speed in a lean from the hips; 0.5.x had 1.25 and 1.15 on the eyes). Not within 0.3 s
// of a blow or a combo, whose body movement is not a dodge (Y in the middle of a combo breaks it).
constexpr float kDodgeSide = 1.10f;
constexpr float kDodgeDown = 1.05f;
constexpr double kDodgeAfterBlow = 0.30;

float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 norm3(Vec3 a) {
    const float l = quest::length(a);
    return l > 1e-6f ? a * (1.0f / l) : Vec3{0, 0, 0};
}

float dead(float v, float dz) {
    const float a = std::fabs(v);
    if (a < dz) return 0;
    return std::copysign(std::min(1.0f, (a - dz) / (1.0f - dz)), v);
}

// Velocity smoothing: about three frames.
Vec3 smooth(Vec3 old, Vec3 now, float dt) {
    const float k = std::clamp(dt / 0.04f, 0.0f, 1.0f);
    return old + (now - old) * k;
}

}  // namespace

MotionEvents Motion::update(const MotionInput& in, PadOut& out) {
    MotionEvents ev;
    const quest::FrameInfo& fi = *in.fi;
    const double now = in.now;
    const float dt = std::max(in.dt, 1.0f / 240.0f);
    const float hdt = in.pose_dt > 0 ? std::clamp(in.pose_dt, 1.0f / 240.0f, 0.25f) : dt;  // the hands' and the head's
    // the controls, swapped for the left-handed (the right hand's work on the left)
    quest::Controls c = fi.controls;
    if (m_s.left_handed) {
        std::swap(c.left_x, c.right_x);
        std::swap(c.left_y, c.right_y);
        std::swap(c.left_click, c.right_click);
        const bool a = c.a, b = c.b;
        c.a = c.x;
        c.b = c.y;
        c.x = a;
        c.y = b;
    }

    // ---- the body: hands and head, tracking space
    for (int h = 0; h < 2; h++) {
        HandTrack& t = m_hand[h];
        const bool valid = fi.hand_valid[h];
        if (valid) {
            const Vec3 p = fi.hand_grip[h].position;
            const float moved = quest::length(p - t.pos);
            const bool jumped = t.valid && moved > kJumpMetres && moved > kJumpSpeed * hdt;
            const bool fresh = !t.valid || jumped;
            const Vec3 v = fresh ? Vec3{0, 0, 0} : (p - t.pos) * (1.0f / hdt);
            t.vel = fresh ? Vec3{0, 0, 0} : smooth(t.vel, v, hdt);
            t.pos = p;
            if (jumped) {
                t.pending = false;
                t.travel = t.peak = t.push_travel = 0;
            }
        } else {
            t.vel = Vec3{0, 0, 0};
        }
        t.valid = valid;
        const float grip = h == 0 ? fi.controls.left_grip : fi.controls.right_grip;
        const float trig = h == 0 ? fi.controls.left_trigger : fi.controls.right_trigger;
        // the grip alone is the fist: the finger on the trigger is never asked
        t.fist = grip_closed(t.fist, grip);
        if (t.fist) t.fist_until = now;
        t.open = !t.fist && trig < 0.3f;
    }
    if (fi.views_valid) {
        const Vec3 p = quest::neck_of(fi.head);
        const Vec3 v = m_head_valid ? (p - m_head_pos) * (1.0f / hdt) : Vec3{0, 0, 0};
        m_head_vel = m_head_valid ? smooth(m_head_vel, v, hdt) : Vec3{0, 0, 0};
        m_head_pos = p;
        m_head_valid = true;
    }
    const Vec3 neck = fi.views_valid ? quest::neck_of(fi.head) : Vec3{0, 0, 0};
    const float head_yaw = quest::tracking_yaw(fi.head.orientation);
    const Vec3 head_fwd{-std::sin(head_yaw), 0, -std::cos(head_yaw)};
    const Vec3 head_right{std::cos(head_yaw), 0, -std::sin(head_yaw)};

    const bool body = in.play && m_s.gestures && fi.views_valid;
    const bool fight = in.combat || in.fighting;
    // no gesture while he holds onto a web or a wall, or flies outside a fight: the arms are for the swing then
    if (in.swinging || in.on_wall || m_trig_down[0] || m_trig_down[1] || m_web_out[0] || m_web_out[1] || in.web_grip_hand >= 0 || m_a_jump ||
        (in.in_air && !fight)) {
        m_quiet_until = now + kQuietAfter;
    }
    if (body && now < m_quiet_until) {
        for (auto& t : m_hand) {
            t.armed = t.push_armed = false;
            t.pending = t.b_held = false;
            t.travel = t.peak = t.push_travel = 0;
            t.aim_until = -10;
        }
        m_x_queue = 0;
        m_last_stroke = now;  // (no dodge from the landing either)
    } else if (body) {
        for (int h = 0; h < 2; h++) {
            HandTrack& t = m_hand[h];
            if (!t.valid) {
                t.pending = t.b_held = false;
                t.travel = t.peak = t.push_travel = 0;
                t.aim_until = -10;
                continue;
            }
            const Vec3 out_dir = norm3(t.pos - neck);
            const float speed = quest::length(t.vel);
            const float radial = dot3(t.vel, out_dir);
            const float ahead = dot3(t.pos - neck, head_fwd);
            // towards the body: the hand's level speed towards the line down through the neck
            Vec3 side{t.pos.x - neck.x, 0, t.pos.z - neck.z};
            side = quest::length(side) > 0.08f ? norm3(side) : head_fwd;
            const float inward = -(t.vel.x * side.x + t.vel.z * side.z);
            // the way back from this hand's last blow
            const bool back = now - t.last_punch < kReturnTime && dot3(t.vel, t.punch_dir) < -0.3f * speed;
            const bool blowing = speed >= kStrokeSpeed && inward < kInwardShare * speed && !back;
            if (!t.pending && (speed < 0.9f || (back && speed > 0.5f))) t.armed = true;
            // the stroke: its travel and peak while it goes on
            if (t.fist && blowing) {
                t.travel += speed * hdt;
                t.peak = std::max(t.peak, speed);
            } else if (!t.pending) {
                t.travel = 0;
                t.peak = 0;
            }
            // a blow counts: the fist armed, the stroke long and fast enough
            if (!t.pending && t.fist && t.armed && t.travel >= kPunchTravel && speed >= m_s.punch_speed &&
                now - t.last_punch > kHandCooldown && now - m_last_punch > kPunchSpacing) {
                t.armed = false;
                t.pending = true;
                t.pending_since = now;
                t.last_punch = now;
                t.punch_dir = norm3(t.vel);
                m_last_punch = now;
            }
            // ... and lands when the fist stops
            if (t.pending) {
                if (speed > t.peak) t.punch_dir = norm3(t.vel);
                t.peak = std::max(t.peak, speed);
                if (speed <= kContactRatio * t.peak || now - t.pending_since >= kContactMax || !t.fist) {
                    t.pending = false;
                    const bool up_down = std::fabs(t.punch_dir.y) > kUpDownShare;
                    if (!up_down || ahead + dot3(t.vel, head_fwd) * 0.05f >= kUpDownAhead) {
                        m_x_queue = std::min(m_x_queue + 1, 2);
                        ev.punched[h] = true;
                        ev.punch_peak[h] = t.peak;
                    }
                    t.travel = 0;
                    t.peak = 0;
                }
            }
            if ((t.fist && blowing && t.travel > 0.05f) || t.pending) m_last_stroke = now;
            // the line for the game's target. A fist on its way out (its stroke 6 cm long at 1.4 m/s, going out from the
            // neck; or a punch counted and not landed yet): from the neck through where the fist is going (where it
            // will be in 60 ms, and half again its direction of travel, so a hook aims across, the way it swings).
            if (t.fist) {
                const bool going_out = blowing && radial >= 0.3f * speed && speed >= kAimSpeed &&
                                       (t.travel >= kAimTravel || t.pending);
                if (going_out) {
                    const Vec3 d = norm3(norm3(t.pos + t.vel * 0.06f - neck) + norm3(t.vel) * 0.5f);
                    if (quest::length(d) > 0.5f) {
                        t.aim = AimLine{kAimPunch, neck, d};
                        t.aim_until = now + kAimHold;
                    }
                } else if (t.pending && t.aim.kind == kAimPunch) {
                    t.aim_until = now + kAimHold;  // slowing to its stop: the line as it was
                }
            }
            // the web shot: in a fight, where the triggers neither jump nor swing, the trigger of an open hand: B for as
            // long as it is held (the seal), along that hand. A fist's trigger is nothing.
            const float trig = h == 0 ? fi.controls.left_trigger : fi.controls.right_trigger;
            if (!t.b_held && in.fighting && !in.pointer_trigger && !t.fist && trig > 0.55f && !m_trig_spent[h]) {
                t.b_held = true;
                t.b_since = now;
                ev.thwipped[h] = true;
            }
            if (t.b_held) {
                const quest::Pose& a = fi.hand_aim[h];
                const Vec3 fwd = norm3(quest::rotate(a.orientation, Vec3{0, 0, -1}));
                if (fwd.y >= kWebMinUp && quest::length(fwd) > 0.5f) {
                    t.aim = AimLine{kAimWeb, a.position, fwd};
                    t.aim_until = now + kWebShotHold;
                }
                if (trig < 0.3f || t.fist || !in.fighting) {
                    t.b_held = false;
                    if (now - t.b_since < kPress) m_b_tap.until = t.b_since + kPress;
                }
            }
            // a palm push (an open hand, open for a moment already, shoved out ahead in a fight): Y, the counter
            const bool pushing = t.open && !t.fist && now - t.fist_until > kOpenedAfter && speed >= kStrokeSpeed &&
                                 radial > 0.6f * speed && dot3(t.vel, head_fwd) > 0.5f * speed;
            t.push_travel = pushing ? t.push_travel + radial * hdt : 0.0f;
            if (speed < 0.7f) t.push_armed = true;
            if (m_s.palm_counter && fight && pushing && t.push_armed && speed >= kPushSpeed &&
                t.push_travel >= kPushTravel && now - m_last_dodge > 0.45) {
                t.push_armed = false;
                t.push_travel = 0;
                m_last_dodge = now;
                m_y.until = now + kPress;
                ev.countered[h] = true;
            }
            ev.aim[h] = now < t.aim_until ? t.aim : AimLine{};
        }
        // the body: a quick lean or duck dodges (and counters), in a fight only; the neck's speed, so a glance or a nod
        // is none, and not the body's own movement in a blow
        if (m_s.head_dodge && fight && m_head_valid && now - m_last_dodge > 0.45 &&
            now - m_last_stroke > kDodgeAfterBlow) {
            const float side = std::fabs(dot3(m_head_vel, head_right));
            const float down = -m_head_vel.y;
            if (side > kDodgeSide || down > kDodgeDown) {
                m_last_dodge = now;
                m_y.until = now + kPress;
                ev.dodged = true;
            }
        }
    } else {
        for (auto& t : m_hand) {
            t.b_held = false;
            t.pending = false;
            t.travel = t.peak = t.push_travel = 0;
            t.aim_until = -10;
        }
        m_x_queue = 0;
    }
    // The B button (the web shot) aims too, with or without the gestures: the line of the hand that holds it, while it
    // is held and kWebShotHold after, when that hand points level or up and ahead (a hand at the hip pointing at the
    // floor leaves the game its own pick). A punch line of that hand stands (the blow is happening now).
    {
        const int bh = m_s.left_handed ? 0 : 1;
        HandTrack& t = m_hand[bh];
        if (in.play && fi.views_valid && c.b && t.valid) {
            const quest::Pose& a = fi.hand_aim[bh];
            const Vec3 fwd = norm3(quest::rotate(a.orientation, Vec3{0, 0, -1}));
            const float flat_ahead = fwd.x * head_fwd.x + fwd.z * head_fwd.z;
            if (fwd.y >= kWebMinUp && flat_ahead > 0.2f && quest::length(fwd) > 0.5f &&
                !(t.aim.kind == kAimPunch && now < t.aim_until)) {
                t.aim = AimLine{kAimWeb, a.position, fwd};
                t.aim_until = now + kWebShotHold;
            }
        }
        if (!in.play || !t.valid) t.aim_until = -10;
        ev.aim[bh] = now < t.aim_until ? t.aim : AimLine{};
    }

    // ---- the sticks
    float lx = dead(c.left_x, m_s.deadzone), ly = dead(c.left_y, m_s.deadzone);
    float rx = dead(c.right_x, m_s.deadzone), ry = dead(c.right_y, m_s.deadzone);
    // swinging: the game's own (swing_style 1, 0.6.3): either trigger is R2; Physics (0, the default): a trigger shoots
    // that hand's web, and R2 comes only with the pull on a web that holds. The hand that holds the swing steers where
    // the stick is left alone.
    const float trig[2] = {fi.controls.left_trigger, fi.controls.right_trigger};
    const bool physics = m_s.swing_style == 0;
    if (m_swing_style != m_s.swing_style) {  // the style changed (the VR menu): every web let go, every trigger spent
        for (int h = 0; h < 2; h++) {
            if (m_web_out[h]) ev.web_let_go[h] = true;
            m_web_out[h] = m_web_swing[h] = false;
            if (m_swing_style >= 0 && trig[h] > 0.3f) m_trig_spent[h] = true;
            m_trig_down[h] = false;
        }
        m_swing_style = m_s.swing_style;
    }
    for (int h = 0; h < 2; h++) {
        const bool was = m_trig_down[h];
        // with the gestures, a trigger pulled in a closed hand or in a fight is never a swing, not even when the hand
        // opens or the fight ends with it still held: a swing begins with a fresh pull of an open hand (and goes on if
        // the hand closes on the web)
        // (in a fight only past the web shot's own 0.55: up to 0.6.3 one frame between the two on the way down spent it,
        // and any but the quickest pull shot nothing; one resting between them as the fight ends is spent then)
        if (trig[h] < 0.3f) m_trig_spent[h] = false;
        else if (!was && !m_web_out[h] && ((body && m_hand[h].fist) || (in.fighting && trig[h] > 0.55f) ||
                                           (m_was_fighting && !in.fighting))) m_trig_spent[h] = true;
        if (!physics) {
            m_trig_down[h] = was ? trig[h] > 0.3f && !in.fighting : trig[h] > 0.55f && !m_trig_spent[h];
        } else {
            HandTrack& t = m_hand[h];
            if (!m_web_out[h]) {
                // the shot: a fresh pull of an open hand, in play, outside the game's combat states (there it is B)
                if (trig[h] > 0.55f && !m_trig_spent[h] && !in.pointer_trigger && !in.fighting && in.play && !in.menus) {
                    const quest::Pose& a = fi.hand_aim[h];
                    const Vec3 fwd = norm3(quest::rotate(a.orientation, Vec3{0, 0, -1}));
                    m_web_out[h] = true;
                    m_web_swing[h] = false;
                    m_pull_travel[h] = 0;
                    m_trig_spent[h] = true;  // (this pull is the shot's: a web let go needs the trigger let go first)
                    ev.web_shot[h] = true;
                    ev.shot_line[h] = AimLine{kAimWeb, a.position, quest::length(fwd) > 0.5f ? fwd : Vec3{0, 0, -1}};
                }
            } else if (trig[h] < 0.3f || in.fighting || !in.play || in.menus || in.web_cut[h]) {
                m_web_out[h] = m_web_swing[h] = false;  // let go (a fight or a menu lets it go too)
                ev.web_let_go[h] = true;
            } else if (m_web_swing[h] && in.web_down[h]) {
                m_web_swing[h] = false;  // on his feet, the web still in his hand
                m_pull_travel[h] = 0;
                m_down_until = now + 0.4;
            } else if (!m_web_swing[h] && in.web_held[h] && in.in_air && now >= m_down_until) {
                m_web_swing[h] = true;  // in the air it bears him as it holds: his fall is the swing's
                ev.web_pulled[h] = true;
                m_pull_travel[h] = 0;
            } else if (!m_web_swing[h] && in.web_held[h] && t.valid) {
                // the pull: the hand drawn back along the web (toward the body), fast enough and far enough
                const Vec3 d = in.web_dir[h];
                const float along = quest::length(d) > 0.5f ? -dot3(t.vel, norm3(d))
                                                            : dot3(t.vel, norm3(neck - t.pos));
                if (along >= kWebPullSpeed) m_pull_travel[h] += along * hdt;
                else if (along < 0.5f) m_pull_travel[h] = 0;
                if (m_pull_travel[h] >= kWebPullTravel) {
                    m_web_swing[h] = true;
                    ev.web_pulled[h] = true;
                    ev.pull_speed[h] = along;
                    m_pull_travel[h] = 0;
                }
            }
            m_trig_down[h] = m_web_swing[h];
        }
        if (m_trig_down[h] && !was && !in.pointer_trigger) m_swing_hand = h;
    }
    m_was_fighting = in.fighting;
    // 0.6.1 A (the owner's list): on the ground, where the game shows none of its A buttons, A is the jump (R2, held as
    // long as A: held on, the swing, as with a trigger); a fresh press in the air held 0.2 s is a flip (the port's,
    // option air_flip), never the game's A; where the game shows an A button (a finisher, a quick-time event, interact)
    // A is the game's.
    const bool a_now = c.a;
    if (a_now && !m_a_was) {
        m_a_since = in.now;
        m_a_flipped = false;
        m_flip_chain = false;
        m_a_jump = in.play && !in.menus && !in.in_air && !in.a_prompt;
    }
    if (!a_now) m_a_jump = false;
    m_a_was = a_now;
    bool a_game = a_now && !m_a_jump;
    if (in.play && !in.menus && in.in_air && a_now && !m_a_jump && !in.a_prompt) {
        a_game = false;
        // 0.6.4 (the owner: hold A, then a stick movement flips that way; he wants side flips and a twirl too): after
        // 0.15 s of A, a flick of the stick picks it: forward a front flip, back a back flip, left or right a side flip
        // (a cartwheel), a diagonal a twirl (a spin round to that side); no flick by 0.45 s: a front flip. With A
        // still held, the stick back at the centre and the last flip done (0.8 s), another flick flips again.
        const float defl = std::sqrt(lx * lx + ly * ly);
        if (m_a_flipped && defl < 0.3f && in.now - m_flip_at > 0.8) {
            m_a_flipped = false;
            m_flip_chain = true;
        }
        if (m_s.air_flip && !m_a_flipped && in.now - m_a_since >= 0.15) {
            int kind = 0;
            if (defl > 0.6f) {
                if (std::fabs(lx) > 0.45f && std::fabs(ly) > 0.45f) kind = lx < 0 ? 5 : 6;
                else if (std::fabs(ly) >= std::fabs(lx)) kind = ly > 0 ? 1 : 2;
                else kind = lx < 0 ? 3 : 4;
            } else if (!m_flip_chain && in.now - m_a_since >= 0.45) {
                kind = 1;
            }
            if (kind != 0) {
                m_a_flipped = true;
                m_flip_at = in.now;
                ev.flip = kind;
            }
        }
    }
    ev.a_jumped = m_a_jump;
    // (Physics: A is the jump alone, a press of R2 as long as A up to 0.3 s: a swing comes only from a web)
    const bool a_r2 = m_a_jump && (!physics || in.now - m_a_since < 0.30);
    const bool grip_web = physics && in.play && !in.menus && in.web_grip_hand >= 0;
    const bool r2 =
        (!in.pointer_trigger && !in.fighting && (m_trig_down[0] || m_trig_down[1] || grip_web)) || a_r2;
    if (!m_trig_down[0] && !m_trig_down[1]) m_swing_hand = grip_web ? in.web_grip_hand : -1;
    else if (m_swing_hand < 0 || !m_trig_down[m_swing_hand]) m_swing_hand = m_trig_down[1] ? 1 : 0;
    if (r2 && !m_r2) ev.swing_started = true;
    if (!r2 && m_r2) ev.swing_ended = true;
    m_r2 = r2;
    ev.swing_hand = r2 ? m_swing_hand : -1;
    bool steered = false;  // the stick is the web hand's (already against the view's forward, not the head's)
    if (in.play && r2 && m_s.swing_steer && lx == 0 && ly == 0 && m_swing_hand >= 0 && fi.hand_valid[m_swing_hand]) {
        const Vec3 aim = quest::rotate(fi.hand_aim[m_swing_hand].orientation, Vec3{0, 0, -1});
        const Vec3 rel = quest::rotate(quest::conjugate(quest::yaw_quat(in.anchor_yaw)), aim);
        const float flat = std::sqrt(rel.x * rel.x + rel.z * rel.z);
        if (flat > 0.25f && aim.y > -0.2f) {  // pointed out and not down at the street
            lx = std::clamp(rel.x / flat, -1.0f, 1.0f);
            ly = std::clamp(-rel.z / flat, -1.0f, 1.0f);
            if (ly < 0) ly = 0;  // a swing does not go backwards: turn instead
            const float len = std::sqrt(lx * lx + ly * ly);
            if (len > 1e-4f) {
                lx /= len;
                ly /= len;
                steered = true;
            }
        }
    }
    // moving where the head looks (first person): the stick turned by the head against the view's forward, and by the
    // view against the game's camera
    if (in.play && (in.move_by_head || in.own_turn) && (lx != 0 || ly != 0)) {
        float a = in.own_turn ? in.own_minus_camera : 0.0f;
        if (in.move_by_head && !steered) a += quest::wrap_angle(head_yaw - in.anchor_yaw);
        // stick (x right, y forward) turned counter-clockwise by a
        const float cs = std::cos(a), sn = std::sin(a);
        const float x2 = lx * cs - ly * sn;
        const float y2 = lx * sn + ly * cs;
        lx = std::clamp(x2, -1.0f, 1.0f);
        ly = std::clamp(y2, -1.0f, 1.0f);
    }
    // turning: smooth (the right stick to the game's camera, or the view's own yaw) or snap (closed on the camera's
    // yaw, so each flick turns the same angle whatever the game's turning speed)
    float cam_rx = 0;
    if (in.play) {
        const float snap = m_s.snap_degrees * quest::kPi / 180.0f;
        if (m_s.turn == 1) {
            const bool flick = std::fabs(rx) > 0.7f;
            if (flick && !m_flick && m_snap_left <= 0) {
                m_snap_dir = rx > 0 ? 1.0f : -1.0f;
                if (in.own_turn) {
                    m_own_yaw = quest::wrap_angle(m_own_yaw - m_snap_dir * snap);
                    ev.snap_turn = true;
                } else if (in.camera_yaw_known) {
                    m_snap_left = snap;
                    m_snap_until = now + 1.2;
                    m_last_cam_yaw = in.camera_yaw;
                    ev.snap_turn = true;
                }
            }
            m_flick = flick ? true : std::fabs(rx) > 0.35f && m_flick;
            if (m_snap_left > 0) {
                if (in.camera_yaw_known) {
                    m_snap_left -= std::fabs(quest::wrap_angle(in.camera_yaw - m_last_cam_yaw));
                    m_last_cam_yaw = in.camera_yaw;
                }
                if (m_snap_left <= 0 || now > m_snap_until) m_snap_left = 0;
                else cam_rx = m_snap_dir;
            }
        } else {
            m_snap_left = 0;
            if (in.own_turn) m_own_yaw = quest::wrap_angle(m_own_yaw - rx * 2.4f * m_s.turn_speed * dt);
            else cam_rx = std::clamp(rx * m_s.turn_speed, -1.0f, 1.0f);
        }
    } else {
        m_snap_left = 0;
        cam_rx = rx;
    }
    if (in.own_turn) {
        // first person: the game's camera is not the view, but the game draws only what its camera sees (it culls the
        // rest), so it is turned, gently, after where the eyes look (the view's own yaw and the head's): the city is
        // there wherever one looks or turns. The view itself is the eyes' (tasm2vr.cpp first_person_x), whatever the
        // camera does.
        cam_rx = 0;
        if (in.play && in.camera_yaw_known) {
            // which way the camera turns for a push, from the camera itself: its yaw moving with each push adds up
            // (> 0: a push to the right turns its yaw down), slowly forgotten. Decided at 0.6 rad of turning; turned
            // round only if it keeps going the other way (1.2 rad), so the camera can never be chased round and round.
            if (m_follow_last_valid && std::fabs(m_follow_last_push) > 0.3f) {
                const float moved = quest::wrap_angle(in.camera_yaw - m_follow_last_yaw);
                if (std::fabs(moved) < 0.5f) {
                    m_follow_score = m_follow_score * 0.995f - moved * (m_follow_last_push > 0 ? 1.0f : -1.0f);
                }
                const float said = m_follow_score > 0 ? 1.0f : -1.0f;
                if ((!m_follow_known && std::fabs(m_follow_score) > 0.6f) ||
                    (m_follow_known && said != m_follow_sign && std::fabs(m_follow_score) > 1.2f)) {
                    m_follow_known = true;
                    m_follow_sign = said;
                    m_follow_score = 0;
                    LOGI("motion: the game's camera turns %s for the stick to the right (first person keeps it after the "
                         "eyes)", m_follow_sign > 0 ? "right" : "left (the other way)");
                }
            }
            const float look = quest::wrap_angle(in.own_minus_camera + quest::wrap_angle(head_yaw - in.anchor_yaw));
            const float dead = 0.10f;
            if (std::fabs(look) > dead) {
                const float past = look - std::copysign(dead, look);
                cam_rx = std::clamp(-past * 1.3f * m_follow_sign, -1.0f, 1.0f);
            }
            m_follow_last_yaw = in.camera_yaw;
            m_follow_last_valid = true;
        } else {
            m_follow_last_valid = false;
        }
        m_follow_last_push = cam_rx;
    } else {
        m_follow_last_valid = false;
        m_follow_last_push = 0;
    }

    // ---- out to the game
    for (double& v : out.value) v = 0;
    out.value[3] = lx;
    out.value[4] = -ly;
    out.value[5] = cam_rx;
    out.value[6] = in.play ? 0.0 : -ry;  // the view's pitch is the head's: the stick's only in menus
    out.value[2] = r2 ? 1.0 : 0.0;
    // a stick's click: the game's once it has been held alone for a moment, for as long as it stays down
    bool click[2];
    for (int i = 0; i < 2; i++) {
        const bool raw = i == 0 ? c.left_click : c.right_click;
        if (!raw) {
            m_click_at[i] = -1;
            m_click_spent[i] = false;
        } else if (m_click_at[i] < 0) {
            m_click_at[i] = now;
        }
        if (in.chord) m_click_spent[i] = true;
        click[i] = raw && !m_click_spent[i] && now - m_click_at[i] >= kClickHold;
    }
    out.value[1] = click[0] ? 1.0 : 0.0;                                 // L2: the game's quick items
    out.value[11] = 0;
    out.value[12] = click[1] ? 1.0 : 0.0;                                // R1: the Special Action
    out.value[17] = c.menu ? 1.0 : 0.0;
    // each blow is a press of its own: one that lands while X is still down waits until the game has seen it let go
    if (m_x.on(now) && m_x_queue > 0 && now - m_x_since > 0.04) m_x.until = now;
    if (!m_x.on(now) && m_x_queue > 0 && !m_x_out) {
        m_x_queue--;
        m_x_since = now;
        m_x.until = now + kPress;
    }
    bool b_hold = false;
    for (const auto& t : m_hand) b_hold = b_hold || t.b_held;
    // 0.6.1: the finisher prompt (HUD button 18) takes only the pad's A (0x3b32e8): a punch then presses A, not X
    const bool finisher = in.finisher_prompt && m_x.on(now) && !c.x;
    ev.finisher_by_punch = finisher;
    out.value[15] = (c.x || m_x.on(now)) && !finisher ? 1.0 : 0.0;  // X: attack
    out.value[13] = c.y || m_y.on(now) ? 1.0 : 0.0;     // Y: dodge
    out.value[16] = !in.menus && (c.b || b_hold || m_b_tap.on(now)) ? 1.0 : 0.0;  // B: web
    out.value[14] = a_game || finisher ? 1.0 : 0.0;     // A (the game's)
    m_x_out = m_x.on(now);
    return ev;
}

int pick_along_line(const float origin[3], const float dir[3], const float (*points)[3], int count, float cone,
                    float max_dist, float radius) {
    // up and down count half: the line and each point's offset with z halved
    float d[3] = {dir[0], dir[1], dir[2] * 0.5f};
    const float dl = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(dl > 1e-4f) || !std::isfinite(dl) || points == nullptr) return -1;
    for (float& v : d) v /= dl;
    int best = -1;
    float best_score = 0;
    for (int i = 0; i < count; i++) {
        const float v[3] = {points[i][0] - origin[0], points[i][1] - origin[1], points[i][2] - origin[2]};
        const float dist = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (!std::isfinite(dist) || dist > max_dist) continue;
        const float s[3] = {v[0], v[1], v[2] * 0.5f};
        const float sl = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
        float off = 0;
        if (sl > 1e-3f) {
            const float c = (s[0] * d[0] + s[1] * d[1] + s[2] * d[2]) / sl;
            if (!(c > 0)) continue;  // beside or behind
            off = std::max(0.0f, std::acos(std::min(c, 1.0f)) - std::atan2(radius, sl));
        }
        if (off > cone) continue;
        const float score = off + 0.0002f * dist;
        if (best < 0 || score < best_score) {
            best = i;
            best_score = score;
        }
    }
    return best;
}

}  // namespace tvr
