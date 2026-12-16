// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: the Touch controllers and the player's body as the game's controller (no D-pad: the game was made
// for a touchscreen, and everything a D-pad did there is in its menus).
//
// Buttons, one for one where the game shows a button (its prompts are an Xbox pad's letters): A, B, X, Y as they are;
// a trigger shoots that hand's web and a pull on it swings (0.6.4 Physics, the default: R2 from the pull; swing_style 1,
// the game's own: either trigger the game's R2, tap: jump, hold: web-swing); Menu its Start (the in-game menu); the left stick moves,
// the right stick turns; the left stick's click held is L2 (the serums the face buttons pick), the right stick's
// click L1/R1 (Special Action).
//
// The body (0.6.3, the owner's rule: the grip alone, on either controller, is ALWAYS a full fist, whatever the finger does
// on the trigger):
//  - a blow thrown with the fist (jab, hook, uppercut, swing)  X, the attack, pressed the moment the fist stops
//  - in a fight, the trigger of an OPEN hand                   B, the web shot, along the hand; held, B held (the seal)
//  - in a fight, an open palm pushed out                       Y, the counter
//  - in a fight, a quick lean or a duck                        Y, the dodge
// None of them while he swings, is in the air outside a fight, or is on a wall, nor for a moment after. The two-handed
// "special combos" of 0.5.x are gone: they pressed L2 with a face button, which is the game's quick ITEMS, and with none
// owned its shop card ("purchase a Spider Serum?") opened in the middle of a fight.
// Swinging: the hand whose trigger holds the swing steers it where the stick is left alone (point it the way to go).
// Aiming (0.6.0): while a fist is on its way out, and while a thwip hand points, the hand's line goes to the game's own
// target choice (MotionEvents.aim, mapped to the world and given to game_events.h combat_aim): the blow and the web go
// to the enemy along it. The B button aims too, by the hand that holds it.
// Plain math on the frame's poses (tests can drive it).
#pragma once

#include "xr.h"

namespace tvr {

// What a hand's line is for (MotionEvents.aim, game_events.h combat_aim).
enum AimKind : int {
    kAimNone = 0,
    kAimPunch = 1,  // a fist thrown: from the neck through where the fist is going
    kAimWeb = 2,    // a thwip hand pointing: along the hand's aim
};

// A hand's line, tracking space (metres; x right, y up, -z the room's forward).
struct AimLine {
    int kind = kAimNone;
    quest::Vec3 origin;
    quest::Vec3 dir;  // unit
};

// The game's target from a hand's line (game_events.cpp's SelectTarget hook): of `count` points (the enemies' chests;
// the game's world, units, z up), the index of the one the line from `origin` along the unit `dir` points at best, or
// -1. A point counts in front of the origin, no farther than `max_dist`, and within `cone` radians of the line, the
// cone widened by `radius` (a body's half width) so that a near one beside the line still counts; up and down count
// half (a fist thrown level at a shorter or a taller enemy). Of those, the least angle off the line wins, with 0.02
// radians added a metre (100 units) of distance.
int pick_along_line(const float origin[3], const float dir[3], const float (*points)[3], int count, float cone,
                    float max_dist, float radius);

struct MotionSettings {
    bool gestures = true;        // punches and web shots
    bool head_dodge = true;      // a quick lean or duck is Y
    bool swing_steer = true;     // the web hand steers a swing the stick leaves alone
    bool palm_counter = true;    // in a fight, an open palm pushed out is Y (the counter)
    float punch_speed = 2.0f;    // m/s at the stroke's peak (Arkham Shadow's)
    int turn = 1;                // 0 smooth, 1 snap
    float snap_degrees = 45.0f;
    float turn_speed = 1.0f;     // smooth turning: the right stick times this
    bool left_handed = false;
    float deadzone = 0.15f;
    bool air_flip = true;        // 0.6.1: A held 0.2 s in the air (a fresh press) flips him (the port's flip)
    // 0.6.4 (option swing_style): 0 Physics: outside the game's combat states an open hand's trigger SHOOTS a web (no R2,
    // no jump: MotionEvents.web_shot); once the lead says it holds (MotionInput.web_held) it bears him: in the air at
    // once, on his feet with a pull of that hand toward where it holds (MotionEvents.web_pulled): R2 from then on for as
    // long as the trigger stays held. Both hands may have a web at the same time: both bear him, R2 goes on.
    // 1 The game's own (0.6.3): the trigger is R2 (a tap jumps, held it swings).
    int swing_style = 0;
};

// 0.6.4 the pull that starts a swing on a web that holds (Physics): the hand drawn toward where the web holds (or the
// neck, if that is not known), this fast along it, this far within a stroke (a slower hand starts the stroke over).
// SpidyVR's yank is 1.3 m/s over 14 cm; a hand that already holds a line needs less to feel it.
constexpr float kWebPullSpeed = 1.1f;
constexpr float kWebPullTravel = 0.12f;

// What the game is shown this frame: HID codes 1..21 (the game's NativeHandleInputEvents).
struct PadOut {
    double value[22] = {};
};

// What happened this frame that the player feels (haptics) or is told (hints).
struct MotionEvents {
    bool punched[2] = {false, false};   // a punch landed (the fist stopped): X pressed this frame
    float punch_peak[2] = {0, 0};       // its stroke's peak speed, m/s (a hard one, 3.2 or more, is felt harder)
    bool countered[2] = {false, false}; // a palm push (Y)
    bool thwipped[2] = {false, false};
    bool dodged = false;
    bool swing_started = false;
    bool swing_ended = false;
    int swing_hand = -1;         // the hand holding a swing (-1: none)
    bool snap_turn = false;      // a snap turn began
    int flip = 0;                // a flip begins: 1 front, 2 back, 3/4 side flip left/right, 5/6 twirl left/right (0.6.4)
    // 0.6.4 Physics swinging (MotionSettings.swing_style 0): a web shot from this hand (its trigger pulled afresh, the
    // hand open, outside the game's combat states): along shot_line (tracking, absolute; the lead flies it and says when
    // it holds); the pull that started the swing on it (R2 from this frame); the trigger let go of a web shot (the lead
    // lets the web go, or it stays with the other hand that has taken hold of it)
    bool web_shot[2] = {false, false};
    AimLine shot_line[2];
    bool web_pulled[2] = {false, false};
    float pull_speed[2] = {0, 0};  // the pull's speed along the web (m/s), for the log and the tug's strength
    bool web_let_go[2] = {false, false};
    bool a_jumped = false;       // 0.6.1: A is the jump now (no A prompt of the game's was shown as it was pressed)
    bool finisher_by_punch = false;  // 0.6.1: a punch pressed A for the game's finisher prompt
    // Each hand's line for the game's target this frame (kind kAimNone: none). A punch's from the moment its stroke is
    // plainly a blow (before X: the game takes its target as the attack begins) until 0.3 s after it lands; a web's
    // while a thwip hand is held out ahead, pointing level or up, and 0.4 s past its thwip; the B button's hand's while
    // B is held and 0.4 s after (the web shot's event takes the target a few steps after B). Tracking space, absolute
    // (not against the anchor): the lead maps origin and dir as relative_to_anchor does, then by map_dir.
    AimLine aim[2];
};

struct MotionInput {
    const quest::FrameInfo* fi = nullptr;
    double now = 0;
    float dt = 1.0f / 72.0f;
    bool play = false;           // in play (not a menu): the body's gestures count
    bool menus = false;          // a game menu: A confirms, the pointer taps, B is Android's back
    bool pointer_trigger = false;  // a trigger is tapping the screen: not the game's R2
    bool chord = false;          // both sticks held (the port's view switch): their clicks are not the game's
    bool combat = false;         // a fight is on (a blow given or taken in the last seconds): the palm push counts
    // 0.6.1 (the game's state machine and HUD, read by the lead): he is in the air or swinging; one of the game's own
    // A buttons is shown (a finisher, interact, a quick-time event, ...: A is the game's then, not the jump); the
    // finisher's (Punsh, HUD button 18) is: a punch presses A
    bool in_air = false;
    bool a_prompt = false;
    bool finisher_prompt = false;
    bool fighting = false;  // 0.6.2: the game's combat states: the triggers never jump or swing
    // 0.6.3: the real time since the last frame's hands (not the display's period: with a dropped frame a hand moves
    // twice as far); 0: `dt`. He holds onto a web or a wall (the game's state machine): no gestures.
    float pose_dt = 0;
    bool swinging = false;
    bool on_wall = false;
    // 0.6.4 Physics swinging: each hand's web holds (the lead's rope: it flew and stuck), and the way from that hand to
    // where it holds (tracking, unit; zero: not known, the pull is then measured toward the neck)
    bool web_held[2] = {false, false};
    quest::Vec3 web_dir[2];
    bool web_cut[2] = {false, false};  // the lead let that hand's web go (the swing is over, he landed): R2 up, and the
                                       // next web needs a fresh pull of the trigger
    bool web_down[2] = {false, false};  // he stands again, the web still in that hand: the swing is over, the web is not
    int web_grip_hand = -1;      // a hand that swings on a web held by its grip (the one that shot it has let go): R2
    float anchor_yaw = 0;        // tracking yaw that the game's camera forward stands for
    // Turning: the game's camera yaw (radians, any zero) this frame and whether it is known; first person turns the
    // view itself (own_yaw) and leaves the game's camera alone.
    bool camera_yaw_known = false;
    float camera_yaw = 0;
    bool own_turn = false;       // first person: the right stick turns `own_yaw`, not the game's camera
    bool move_by_head = false;   // the left stick moves where the head looks (first person)
    float own_minus_camera = 0;  // first person: own yaw - camera yaw (the stick is turned by it)
};

// The grip makes the fist: closed at half its travel, open again below 0.35 (no flicker at the edge).
inline bool grip_closed(bool was, float grip) { return grip > (was ? 0.35f : 0.5f); }

class Motion {
public:
    bool fist(int h) const { return m_hand[h].fist; }
    void configure(const MotionSettings& s) { m_s = s; }
    // The swing style in use this frame (0 Physics in first person only: third person has no hand a web leaves).
    void set_swing_style(int style) { m_s.swing_style = style; }
    int swing_style() const { return m_s.swing_style; }
    // One frame: `out` gets every code's value.
    MotionEvents update(const MotionInput& in, PadOut& out);
    // First person: the view's own yaw, turned by the right stick (radians, the camera's zero).
    float own_yaw() const { return m_own_yaw; }
    void set_own_yaw(float y) { m_own_yaw = y; }
    bool turning() const { return m_snap_left > 0; }

private:
    struct HandTrack {
        bool valid = false;
        quest::Vec3 pos, vel;
        bool fist = false;          // the grip is held (and nothing else is asked: grip_closed)
        bool open = false;
        double fist_until = -10;    // the last moment it was a fist
        quest::Vec3 punch_dir;      // the last blow's direction: its way back is no blow
        // the line for the game's target (MotionEvents.aim)
        AimLine aim;
        double aim_until = -10;
        bool armed = true;          // the punch has slowed since the last: another may start
        double last_punch = -10;
        float travel = 0;           // the fist's stroke: metres moved at blow speed, not back towards the body
        float peak = 0;             // ... and its peak speed
        bool pending = false;       // a punch counted, landing when the fist stops
        double pending_since = 0;
        float push_travel = 0;      // the open hand's push outwards
        bool push_armed = true;
        bool b_held = false;        // this hand's trigger is holding B (the web shot)
        double b_since = 0;
    };
    struct Pulse {                  // a button held for a little while
        double until = 0;
        bool on(double now) const { return now < until; }
    };
    MotionSettings m_s;
    HandTrack m_hand[2];
    // the neck the head turns about (quest::neck_of): a dodge is the body moving, never the head turning or nodding
    bool m_head_valid = false;
    quest::Vec3 m_head_pos, m_head_vel;
    double m_last_dodge = -10;
    double m_last_punch = -10;
    double m_last_stroke = -10;     // a fist's stroke was building (or a punch landing): no dodge from it
    double m_quiet_until = -10;     // no gestures before this: a swing, a wall, the air (and a moment after)
    Pulse m_x, m_y, m_b_tap;
    bool m_x_out = false;           // X as the game was last shown it
    int m_x_queue = 0;              // blows landed while X was still down: pressed after it is let go
    double m_x_since = -10;
    bool m_trig_down[2] = {false, false};
    bool m_trig_spent[2] = {false, false};  // pulled as a fist's or a web shot's: never a swing until let go
    bool m_was_fighting = false;
    // 0.6.4 Physics: a web out of this hand (its trigger held since the shot), the swing begun on it by a pull, the
    // pull's stroke so far (metres along the web), and R2 let go until then (a swing passed from hand to hand: the game
    // starts a new swing only on a fresh press)
    bool m_web_out[2] = {false, false};
    bool m_web_swing[2] = {false, false};
    float m_pull_travel[2] = {0, 0};
    double m_down_until = -10;   // Physics: he has just come to stand: his web does not bear him again at once
    int m_swing_style = -1;  // the style last frame (a change lets every web go)
    // a stick's click is the game's only once it is held alone this long (recentring clicks both, one a moment before)
    double m_click_at[2] = {-1, -1};
    bool m_click_spent[2] = {false, false};
    // 0.6.1: A: pressed when (now), whether this press is the jump, whether its hold already flipped
    bool m_a_was = false;
    double m_a_since = -1;
    bool m_a_jump = false, m_a_flipped = false;
    // 0.6.4 flips: when the last began, and whether the stick came back to centre since (another flick may follow)
    double m_flip_at = -10;
    bool m_flip_chain = false;
    int m_swing_hand = -1;
    bool m_r2 = false;
    // turning
    float m_own_yaw = 0;
    // First person: the game's camera turned after the view (its culling: the game draws what its camera sees). Which
    // way the game turns its camera for a stick to the right is learned from the camera itself the first time (+1:
    // right turns its yaw down, as the port's own turning).
    float m_follow_sign = 1.0f;
    bool m_follow_known = false;
    float m_follow_score = 0;
    float m_follow_last_yaw = 0;
    bool m_follow_last_valid = false;
    float m_follow_last_push = 0;
    bool m_flick = false;
    float m_snap_left = 0;          // radians still to turn (snap)
    float m_snap_dir = 0;
    float m_last_cam_yaw = 0;
    double m_snap_until = 0;
};

}  // namespace tvr
