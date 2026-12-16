// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: what the game does that the VR side answers (haptics, the camera's field of view), told by hooks in
// the game's code (game/guest.cpp installs game_hook_list()). Hooks run on the game's thread inside its step; the VR
// side reads the events after the step.
//
// EVERY hook must be at an exact entry of a function RedMemories' AOT library compiled (or one of its two hook points):
// a hook anywhere else makes the runtime's aot::init turn the whole recompiled engine off and run the game on the JIT
// (libtasmr.so 0xc0918..0xc0f18; 0.4.0, 0.5.0, 0.5.2 and 0.5.3 ran so). tools/hook_check.py fails such a hook. A hook at
// an entry, returning false, goes on in the AOT copy (rt_call 0xc18d0): a "route" hook on the entry never makes a hook
// inside the function reachable.
#pragma once

#include <vector>

#include "game/guest.h"

namespace tvr {

// The port's hooks in the game's code.
const std::vector<guest::HookSpec>& game_hook_list();

struct GameEvents {
    int hits_given = 0;    // the player's blows that landed this frame
    int hits_taken = 0;    // blows the player took
    int spider_sense = 0;  // the game showed its spider-sense over him (a blow is coming)
    bool web_fired = false;  // (unused; kept for the callers) see swing_webs and shots
    // His animation events (0x2f1f38, the moment the animation reaches them), counted since the last take:
    int landings = 0;       // "landing_sound": his feet meet the ground after a fall or a jump
    int swing_webs = 0;     // "swing_web_shoot": a swing's web leaves his hand
    int shots[2] = {0, 0};  // "combatshootl" / "combatshootr" (and "combatshootboth", the seal's ball shots): the web
                            // shot leaves his left [0] / right [1] hand
    int heavy_punches = 0;  // "heavypunch": a heavy blow's moment (a finisher)
    int steps = 0;          // "step_sound": a footstep
    int counters = 0;       // "counterstart": his counter begins
    // The port aimed the game's target pick (SelectTarget, from the hands' lines): the enemy's id, -1 none this frame.
    int aimed_id = -1;
    int aimed_kind = 0;     // AimKind (motion.h) of the line that picked it
    int aimed_hand = -1;
};

// The events since the last call, cleared.
GameEvents take_game_events();

// 0.6.1: the hand the next swing's web leaves (the port's: 0 his left, 1 his right; -1 the game's own choice). The
// swing's "swing_web_shoot" event (0x2f1f38) then sets the game's own byte player+0x361 (0 his right, 1 his left),
// which 0x2ef080 reads as it shoots the web (report_controls: the game writes it itself at 0x2d85f8 and 0x2d914c).
void set_swing_hand(int port_hand);
// How many swing webs the port put in a hand since the last call (the log).
long swing_hands_set();
// 0.6.1: the game's HUD buttons (report_controls B2: the state manager [0x134edb8], its current state's HUD +0x24,
// button i at [[hud+0xc]+4i], +0x10 shown, +0x11 enabled; valid in play only). Whether one of the buttons the pad's A
// presses is shown (0x3b32e8's list: 2 Survey, 3 Manual, 18 Punsh (the finisher), 0 Interact, 1 NextCondition,
// 4 AvoidQte, 6 Action, 9 Grapple, 14 Super, 17 Time); `finisher` whether button 18 is.
bool hud_a_prompt(bool& finisher);
// 0.6.1: the web pull up (the owner: "pull myself off the ground with a web"). Until `until_seconds` (the port's clock,
// as set_web_pull_now gives it) the game's own check for its StraightUp move (0x2da5a0, CanMCDoStraightUpJump: Jump
// released within 150 ms, the Web Lift skill, room above) answers yes; the game's graph asks it only from ReadySwing and
// SwingOut (report_controls B6), so the pull comes out of the swing a held trigger starts. Counted for the log.
void set_web_pull(double until_seconds, double now_seconds);
long web_pulls_given();
// 0.6.4 Physics swinging (option swing_style 0): the point the game's next swing hangs from: his web's end (world, game
// units), or `on` false for the game's own pick. The Swing state's enter (0x2ef280, hooked) takes the player's hold
// point player+0x354..+0x35c as its pivot and the rope's length from it: the hook puts this point there first; the
// web line's update puts it at his swing line's end point too (swing_anchor_line). Set before each game step.
void set_swing_anchor(bool on, const float world[3]);
void swing_anchor_line(std::uint32_t web);  // (engine_camera_web_hook: r0 the line)
struct SwingAnchorStats {
    long enters = 0;    // the Swing state entered (the hook ran)
    long pivots = 0;    // ... and hung from the port's anchor
    long lines = 0;     // line updates whose end point was put at it
    long refused = 0;   // an anchor set but the state's player not the player: the game's own pick
    float rope_units = 0;  // the rope's length at the last pivot given (game units)
    float reeled_units = 0;  // ... and how much of it was taken in (set_swing_reel)
    float least_units = 0;   // the shortest the rope was made (0: not at all)
};
SwingAnchorStats swing_anchor_stats();  // since the last call
// 0.6.4 the swing's rope taken in (web_swing.h swing_reel): while a swing hangs from the port's anchor, each update of
// the Swing state (0x2dae3c, hooked: r0 the state, r1 the ms, r2 the player) first makes its rope (state+0x2c) shorter
// by `units_per_second`, never under `least_units`, never longer. Set before each game step; 0: left alone.
void set_swing_reel(float units_per_second, float least_units);

// The hands' lines for the game's target pick, set before each game step (the same frame's lines MotionEvents.aim
// gives, mapped to the world as CamPlan.web_offset is). kind 0 (AimKind kAimNone) for a hand with none. Both kinds 0:
// the game picks its own target.
struct CombatAim {
    int kind = 0;            // AimKind: 1 a fist on its way out, 2 a web hand pointing
    float from_eye[3] = {};  // the line's start from the eyes' centre (game units, world axes)
    float dir[3] = {};       // the line's direction (unit, world axes)
};
void combat_aim(const CombatAim aim[2], long frame);

// For the log.
struct CombatStats {
    long select_calls = 0;   // SelectTarget runs seen
    long aimed = 0;          // ... the port picked the target (the original skipped)
    long set_calls = 0;      // ... and called the game's setter (the target changed)
    long no_owned_eye = 0;   // a line was set but first person had no eye this frame: the game picked
    long none_on_line = 0;   // a line was set but no enemy lay along it: the game picked
    long bad_set = 0;        // the enemy set read wrong (count, a node, a loop): the game picked
    long events = 0;         // animation events seen
    int last_count = 0;      // enemies in his set at the last line
};
CombatStats combat_stats();

}  // namespace tvr
