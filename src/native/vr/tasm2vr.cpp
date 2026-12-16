// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio/sound_feel.h"
#include "vr/tasm2vr.h"

#include <EGL/egl.h>
#include <GLES3/gl32.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "core/crash.h"
#include "core/host.h"
#include "core/log.h"
#include "core/mat.h"
#include "core/profile.h"
#include "gl/gl_layer.h"
#include "gl/scene_size.h"
#include "gl/skin_ik.h"
#include "game/guest.h"
#include "vr/civilians.h"
#include "vr/cutscene.h"
#include "vr/engine_camera.h"
#include "vr/eye_frustum.h"
#include "vr/game_events.h"
#include "vr/minimap.h"
#include "vr/motion.h"
#include "vr/overlay.h"
#include "vr/phone.h"
#include "vr/player.h"
#include "vr/settings.h"
#include "vr/space_warp.h"
#include "vr/spidey_sense.h"
#include "vr/swing_drive.h"
#include "vr/swing_physics.h"
#include "vr/vr_menu.h"
#include "xr.h"

namespace tvr::vr {
namespace {

using quest::Pose;
using quest::Quat;
using quest::Vec3;

// ---------------------------------------------------------------------------------------------------------------
// The game's natives (the runtime's own, which ours call)

struct Natives {
    void (*step)(JNIEnv*, jclass) = nullptr;
    void (*resize)(JNIEnv*, jclass, jint, jint) = nullptr;
    void (*init)(JNIEnv*, jclass) = nullptr;
    void (*init_gl)(JNIEnv*, jclass) = nullptr;
    void (*touch)(JNIEnv*, jclass, jint, jint, jint, jint) = nullptr;
    void (*key_down)(JNIEnv*, jclass, jint) = nullptr;
    void (*key_up)(JNIEnv*, jclass, jint) = nullptr;
    void (*hid_event)(JNIEnv*, jclass, jint, jdouble) = nullptr;
    void (*hid_connected)(JNIEnv*, jclass, jstring) = nullptr;
    void (*hid_disconnected)(JNIEnv*, jclass) = nullptr;
};
Natives g_nat;

JavaVM* g_vm = nullptr;
jclass g_gl_lib = nullptr;       // com/gameloft/glf/GL2JNILib
jclass g_gl_activity = nullptr;  // com/gameloft/glf/GL2JNIActivity
jclass g_hid_bridge = nullptr;   // ...GLUtils/controller/NativeBridgeHIDControllers
jclass g_std_hid = nullptr;      // ...GLUtils/controller/StandardHIDController
jclass g_revived = nullptr;      // com/redmemories/asm2/Revived
jfieldID g_fid_action = nullptr;     // GL2JNIActivity.C: true in play, false in menus
jfieldID g_fid_listening = nullptr;  // StandardHIDController.e: the game listens for a controller
jfieldID g_fid_game = nullptr;       // Revived.game: the game's activity
// The port's VR options in the headset and its notes' pictures (InGameOptions.java, ours, in the game's process)
jclass g_opts = nullptr;
jmethodID g_opts_open = nullptr, g_opts_close = nullptr, g_opts_input = nullptr, g_opts_render = nullptr,
          g_opts_note = nullptr;
// 0.6.4 the phone's screen (PhoneUi.java) and the port's own sounds (VrSound.java), ours, in the game's process
jclass g_phone_cls = nullptr, g_sound_cls = nullptr;
jmethodID g_ph_open = nullptr, g_ph_wake = nullptr, g_ph_close = nullptr, g_ph_game_closed = nullptr,
          g_ph_status = nullptr, g_ph_options = nullptr, g_ph_summary = nullptr, g_ph_input = nullptr,
          g_ph_render = nullptr, g_sound_play = nullptr, g_sound_hold = nullptr;

// ---------------------------------------------------------------------------------------------------------------
// State

quest::Headset* g_headset = nullptr;
bool g_xr_tried = false;
jobject g_activity = nullptr;
VrMenu g_menu;

bool g_anchored = false;
Vec3 g_anchor_pos;
float g_anchor_yaw = 0;
float g_hud_yaw = 0;
float g_hud_pitch = 0;
// a fight is on until then (a blow given or taken: game_events' hooks): the palm counter counts, the HUD keeps closer
double g_combat_until = -1;
bool in_combat(double now) { return now < g_combat_until; }

// The game's own combat states (0x27..0x35: report_controls).
bool player_fighting() {
    const int type = player_move_type();
    return type >= 0x27 && type <= 0x35;
}

// 0.6.3: where his web comes out: the shooter on the inside of the wrist, just under the heel of the hand.
Vec3 web_shooter(const Vec3& wrist, const Vec3& fingers, const Vec3& back) {
    return wrist + fingers * 0.015f - back * 0.028f;
}

// 0.6.4 Physics swinging (option swing_style 0, first person; web_swing.h): each hand's own web. Its start and its end
// are kept in the game's world (he moves past them) and laid into the room as it is each frame, after the game's step.
struct PhysWeb {
    WebRope rope;
    float from_w[3] = {}, end_w[3] = {};  // the world (game units): where it left the wrist, where it ends
    bool placed = false;
    double lost_at = -1;       // the room not known since (no first person view for a moment)
    // the depth along the shot: asked whole, then between the two points a surface lies between (finer)
    int ask = 0;               // the number of the shot asked now (0: none)
    bool fine = false;
    RayAnswer coarse;
    // the swing on it
    double pulled_at = -10;    // the pull
    bool swung = false;        // the game's Swing state was seen since
    double out_since = -1;     // ... and is over since
    bool anchor_ok = false;    // the game was given its end as the pivot (anchor_for_game), as of this frame
    float to_game = 0;         // the strand's end eased to where the game's own line ends (its own pick), 0..1
    // the hand
    float haul = 0;            // m/s back along the web, smoothed
    Vec3 hand_was;
    bool hand_known = false;
    bool cut = false;          // let go by the port: for the motion's next frame
    double shot_until = -1;    // a shot whose hand was not tracked: it leaves when the hand is back, up to this time
    bool by_grip = false;      // the hand that shot it has let go: this one holds it, by its grip
    int hold_id = 0;           // this hold on it (RopeHold.id)
    float pull_was = 0;        // (its jerks: the strand quivers)
    bool stood = false;        // for the motion's next frame: he stands, the web still holds
};
PhysWeb g_phys[2];
// 0.6.4 (the owner: "you can grab the web to pull yourself up with either hand"): the other hand's web taken hold of by
// this one, its grip closed round it. Nearer to where it sticks, it bears him; the other lets go or holds on below.
struct WebTake {
    bool on = false;
    bool near_it = false;
    int id = 0;
};
WebTake g_take[2];
float g_grip_now[2] = {0, 0};
int g_hold_ids = 0;
Yank g_yank[2];
float g_yank_way[2] = {0, 0};  // m/s of that hand back along its web, hardly smoothed
DriveAsk g_drive;              // what the swing is asked for (swing_drive.h), as the last frame left it
bool g_physics_on = false;     // this frame: Physics in first person
int g_phys_shots = 0;
float g_ground_up = NAN;       // the ground he last stood on (metres up), and when
double g_ground_at = -100;
struct PhysStats {             // the 10 s log
    long shots[2] = {}, caught[2] = {}, surface[2] = {}, missed[2] = {}, pulled[2] = {}, let_go[2] = {}, passed = 0;
    long answers = 0, unseen = 0, fine = 0, anchor_frames = 0, anchor_no = 0, cut_out = 0, cut_land = 0, stood = 0, taken[2] = {0, 0}, handed = 0, zips = 0;
    long enters = 0, pivots = 0, lines = 0, refused = 0, strand_frames[2] = {};
    double caught_sum = 0;     // metres
    float rope = 0, haul_most = 0, zip_most = 0;
};
PhysStats g_ps;

bool g_big_screen = false;  // the player's choice (the view option, live from the VR menu since 0.6.2)
// 0.6.1: the game's cutscenes, in its own camera on the big screen, placed where he faced as one began (cutscene.h)
Cutscene g_cutscene;
Pose g_cutscene_pose;
bool g_cutscene_placed = false;
constexpr bool kCutsceneWide = false;  // the game's picture holds 16:9 content whatever its own shape
long g_cutscenes = 0;
double g_cutscene_seconds = 0;  // on the screen or around him in all (the log)
long g_action_shot_frames = 0;
// 0.6.2 cutscenes around him in 3D (option "cutscenes" 0, the default; the owner: "fully immersive, not first person,
// not a screen"): the engine's camera hung at the cutscene's own (CamPlan.at_game_camera), the head free to look round,
// both eyes exact (the owned path), his body the game's. The head's turn and place count from where he faced and stood
// as the cutscene began (again after a recentre), so its camera is ahead of him whichever way he stood.
bool g_cine_3d = false;            // this frame: the cutscene around him
bool g_cine_fell_back = false;     // this cutscene on the screen after all (the eyes' matrices never came: kCineWait)
double g_cine_wait_since = -1;     // a cutscene around him waiting for the eyes' matrices (black meanwhile) since
constexpr double kCineWait = 2.0;  // ... at most this long
bool g_cine_origin_set = false;
float g_cine_yaw0 = 0;             // the head's yaw against the anchor as it began
Vec3 g_cine_pos0;                  // the eyes' centre against the anchor as it began
constexpr float kCineReach = 0.5f; // the head moves the view 1:1 this far from there (metres), no further
// camera cuts (the game camera's place or forward jumping in a frame: a cut for smoother motion too)
constexpr float kCineCutMetres = 1.0f, kCineCutCos = 0.94f;  // more than 1 m, or 20 degrees, in a frame
bool g_cine_last_valid = false;
float g_cine_last_pos[3] = {}, g_cine_last_fwd[3] = {};
long g_cine_cuts = 0;              // this cutscene's, and all
long g_cine_cuts_all = 0;
long g_cine_3d_count = 0, g_cine_screen_count = 0;  // cutscenes shown each way
long g_cine_frames = 0, g_cine_owned = 0;           // frames around him, and of those drawn from the hook's camera
bool g_cine_this_3d = false;       // the one playing was shown around him (its end: no recentre, a fade)
long g_last_cam_frame = -1;
int g_frames_since_camera = 1000;
int g_replay_error_frames = 0;
bool g_was_3d = false;

// The world's up (0.5.2): the game camera's own up, its code's input to the engine's lookAt (engine_camera.h), which
// is up in every picture the game shows. 0.5.1 read it from the shaders' view (gl_layer decompose: the view row 1
// times the sign of the projection's y), got -Z from a projection that flips y, and drew first person upside down.
// 0.6.1: the game's world is +Z up, PROVEN (his skeleton and the game's data: notes/swarm/session13/report_skeleton.md;
// 0.5.2's log, 288 of 320 frames), so it is known from the start. 0.6.0 learned it from the game camera's up DURING THE
// LOADING, where the engine's default camera has Irrlicht's up (0, 1, 0): "+Y up, 40 of 40 frames", and the whole room
// was turned 90 degrees (rolled views, the head's direction wrong, "on a wall" all the time: session 17's test). The
// votes now count in play only (his head found) and are a check: a disagreement is logged, never followed.
int g_up_votes[3][2] = {};
int g_up_vote_total = 0;
bool g_up_known = true;
int g_up_axis = 2;
float g_up_sign = 1;
// The game's projection's y (+1 as GL's, -1 flipped): the shaders' view row 1 against the camera's true up. The eyes'
// matrices (eye_correction) keep it.
int g_projy_votes[2] = {};
bool g_projy_known = false;
float g_proj_y = 1;
// 0.6.0 smoother motion (space_warp.h): the frames' views, and the recentres (a recentre is a cut)
SpaceWarp g_warp;
bool g_warp_on = false;          // this frame's motion goes to the headset (the scene's depth is copied for both eyes)
long g_anchor_serial = 0;
long g_profile_frames = 0;       // 3D frames drawn while the profiler ran (its report's frames)
double g_profile_since = -1;     // when it started

bool g_announced = false;
// The game's own steps run so far. Nothing is sent to the game's input (its touch, keys, the controller and its
// buttons) before it has run a while: its input code is built by its first frames, and a call into it before that can
// crash it (0.2.0 announced the controller in the very first frame, before the game had run once).
long g_game_steps = 0;
constexpr long kStepsBeforeInput = 90;
bool game_ready() { return g_game_steps >= kStepsBeforeInput; }

// The game's step (counted).
void game_step(JNIEnv* env, jclass cls);
double g_sent[22];
bool g_sent_valid[22];
bool g_back_down = false;
bool g_touch_down = false;
int g_touch_x = 0, g_touch_y = 0;
bool g_trigger_down[2] = {false, false};
int g_pointer_hand = 1;
bool g_on_screen = false;
GLuint g_blit_fbo = 0;
long g_frames = 0;
double g_last_stats = 0;

// ---------------------------------------------------------------------------------------------------------------
// Java

bool static_bool(JNIEnv* env, jclass cls, jfieldID fid, bool fallback) {
    if (cls == nullptr || fid == nullptr) {
        return fallback;
    }
    const bool v = env->GetStaticBooleanField(cls, fid) != JNI_FALSE;
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return fallback;
    }
    return v;
}

jclass global_class(JNIEnv* env, const char* name) {
    jclass local = env->FindClass(name);
    if (local == nullptr) {
        env->ExceptionClear();
        LOGW("vr: class %s not found", name);
        return nullptr;
    }
    auto global = static_cast<jclass>(env->NewGlobalRef(local));
    env->DeleteLocalRef(local);
    return global;
}

jfieldID static_field(JNIEnv* env, jclass cls, const char* name, const char* sig) {
    if (cls == nullptr) {
        return nullptr;
    }
    jfieldID f = env->GetStaticFieldID(cls, name, sig);
    if (f == nullptr) {
        env->ExceptionClear();
        LOGW("vr: field %s not found", name);
    }
    return f;
}

// ---------------------------------------------------------------------------------------------------------------
// The game's input

void hid(JNIEnv* env, int code, double value) {
    if (code < 1 || code > 21 || g_nat.hid_event == nullptr || !g_announced || !game_ready()) {
        return;
    }
    if (g_sent_valid[code] && g_sent[code] == value) {
        return;
    }
    g_sent[code] = value;
    g_sent_valid[code] = true;
    g_nat.hid_event(env, g_hid_bridge, code, value);
}

void touch(JNIEnv* env, int action, int x, int y) {
    if (g_nat.touch != nullptr && game_ready()) {
        g_nat.touch(env, g_gl_lib, action, x, y, 0);
    }
}

void touch_release(JNIEnv* env) {
    if (g_touch_down) {
        touch(env, 0, g_touch_x, g_touch_y);
        touch(env, 0, -2000, -2000);
        g_touch_down = false;
    }
}

void key(JNIEnv* env, bool down, int code) {
    auto fn = down ? g_nat.key_down : g_nat.key_up;
    if (fn != nullptr && game_ready()) {
        fn(env, g_gl_lib, code);
    }
}

void release_all(JNIEnv* env) {
    for (int code = 1; code <= 21; code++) {
        hid(env, code, 0.0);
    }
    touch_release(env);
    if (g_back_down) {
        key(env, false, 4);
        g_back_down = false;
    }
}

// The controller is told to the game once it listens for one (its controller system up).
void announce(JNIEnv* env) {
    if (!game_ready() || g_fid_listening == nullptr) return;  // its controller code not up yet (or not found: never)
    const bool listening = static_bool(env, g_std_hid, g_fid_listening, false);
    if (!g_announced && listening && g_nat.hid_connected != nullptr) {
        crash::Phase phase("vr: telling the game a controller is connected (its NativeControllerConnected)");
        LOGI("vr: the game listens for a controller (after %ld of its frames): telling it the Touch controllers are one",
             g_game_steps);
        jstring name = env->NewStringUTF("Xbox Wireless Controller");
        g_nat.hid_connected(env, g_hid_bridge, name);
        env->DeleteLocalRef(name);
        g_announced = true;
        std::fill(std::begin(g_sent_valid), std::end(g_sent_valid), false);
        LOGI("vr: the Touch controllers are the game's controller");
    } else if (g_announced && !listening) {
        release_all(env);
        if (g_nat.hid_disconnected != nullptr) {
            g_nat.hid_disconnected(env, g_hid_bridge);
        }
        g_announced = false;
        LOGI("vr: the game stopped listening for a controller");
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The port's own state beyond the game's input

Motion g_motion;
Overlay g_overlay;
PhoneRenderer g_phone_gl;         // 0.6.4: Spider-Man's phone in his hand, drawn in each eye (vr/phone.h)
bool g_played = false;            // 3D play was seen this run (the phone is for menus after it)
int g_view_choice = 0;            // 0 the setting's 3D camera, 1 the other 3D camera, 2 the big screen (both sticks)
bool g_first_person = false;      // this frame's 3D is first person
bool g_fp_told_lost = false;
bool g_own_yaw_set = false;
bool g_yaw_sign_known = false;
float g_yaw_sign = 1;
// the frame's views, for the matrices made from the frame's own camera (corr_from_camera)
Pose g_frame_rel[2];
Pose g_frame_centre;              // first person: the eyes' centre against the anchor (the view the engine is given)
Pose g_frame_rel_c[2];            // ... and each eye against it
bool g_frame_owned = false;       // the frame's camera is the one the hook gave the engine
// the log: his movement against the stick (does the game take the stick against its own camera?)
float g_move_last[3] = {};
bool g_move_last_valid = false;
double g_move_err_own = 0, g_move_err_game = 0;
int g_move_samples = 0;
float g_frame_fov[2][4];
bool g_frame_3d = false;
// the frame's hands (fingers, and held back where they touched last frame), for Spider-Man's own arms (skin_ik)
HandInput g_frame_hand[2];
bool g_frame_hands_valid = false;
// 0.5.3: the body's gestures counted for the 10 s log (what fired, what the hands did)
struct GestureCount {
    long punches = 0, thwips = 0, counters = 0, dodges = 0, swings = 0, frames = 0, fist_frames = 0;
    double peak_sum = 0, peak_least = 0, peak_most = 0;  // 0.6.0: the punches' stroke speeds (m/s): the threshold's data
};
GestureCount g_gest;
// 0.6.0: what the game did over the 10 s log's window (game_events: its hooks), and how the gestures turned out: a punch
// or thwip followed by a blow of his landing within 1 s (the time between, ms), the game's pick aimed by each hand
struct GameCount {
    long given = 0, taken = 0, sense = 0, landings = 0, swing_webs = 0, shots[2] = {}, heavy = 0, counters = 0,
         steps = 0, aimed[2] = {}, strikes = 0, strikes_landed = 0;
    double land_ms_sum = 0, land_ms_most = 0;
};
GameCount g_gc;
double g_gc_strike_at = -1;  // the last punch or thwip not yet followed by a landed blow
long g_ik_posed_frames[2] = {0, 0}, g_ik_head_hidden = 0, g_ik_frames = 0;
// 0.6.0: his whole body over the 10 s log's window (skin_ik Status: body, turned, head_off)
long g_ik_body_frames = 0;
// 0.6.0: how near his drawn hands came to the controllers (the IK's accuracy): his posed wrist against the hand's target
// wrist (cm) and his hand's line (wrist to the middle finger) against the target's fingers (degrees), each hand, over the
// 10 s log's window, in frames that arm followed
glx::skin::Targets g_last_targets;
double g_hand_err_sum[2] = {}, g_hand_err_most[2] = {}, g_hand_turn_sum[2] = {}, g_hand_turn_most[2] = {};
long g_hand_err_n[2] = {};
float g_ik_turned_most = 0, g_ik_head_off_most = 0;
// 0.6.1: his arm's reach as stretched (game units, shoulder to wrist; his own is 44.1 cm), and the bend between his
// forearm and hand in the settled frames (degrees), each hand, for the 10 s log
float g_ik_reach = 0;
long g_ik_bend_n[2] = {};
double g_ik_bend_sum[2] = {};
float g_ik_bend_most[2] = {};
// the comfort
float g_vignette = 0;
float g_blink = 0;
bool g_cam_motion_valid = false;
float g_cam_last_pos[3] = {};
float g_cam_last_yaw = 0;
// the phone
bool g_poke_down = false;
int g_pointer_lock = -1;          // the hand the pointer must be (the phone's other hand), -1 either
// the last 3D picture of each eye, small, behind the phone
GLuint g_snap_tex[2] = {0, 0};
GLuint g_snap_fbo[2] = {0, 0};
int g_snap_w = 0, g_snap_h = 0;
bool g_snap_valid = false;
long g_snap_tick = 0;
// 0.6.4 the game held while the Quest menu is up (hold_frame): since when (-1 not held), its frames; the last frame
// showed the eyes (3D)
double g_held_since = -1;
long g_held_frames = 0, g_holds = 0;
bool g_eyes_last = false;
// 0.6.4 the stall watchdog (GameHooks.java's): the game's thread's last time in the port's frame, for the Java side
jclass g_hooks = nullptr;
jfieldID g_fid_hooks_frame = nullptr;
// CPU time of the frame's parts (ms, summed since the last 10 s line): the game's step (its update and draw calls,
// recorded), the replay (the right eye) and the port's work after it, the frame to the headset
double g_t_step = 0, g_t_end = 0, g_t_finish = 0;
// 0.6.0: the game's step alone (its update and draw calls), for the log: the longest in 10 s, how many over 20 and 50 ms,
// the steps before the first 3D frame (the loading: the recompiled engine's sign), every step over 250 ms (at most 60)
double g_step_most = 0, g_steps_ms_total = 0, g_first_3d_at = -1;
long g_steps_over20 = 0, g_steps_over50 = 0, g_steps_slow_told = 0;
long g_t_frames = 0;             // the snapshot is kept every 8th 3D frame (two half-size blits a frame saved)
// the HUD panel in 3D: where it hung last frame (tracking space; the markers' plane) and how many drawn frames the
// game drew nothing on it (hidden after 10: no copy, no layer)
Pose g_hud_last;
bool g_hud_last_valid = false;
float g_hud_last_w = 0, g_hud_last_h = 0;
int g_hud_empty_frames = 0;
Pose g_snap_pose[2];
float g_snap_fov[2][4];
// the views the eyes' targets were last drawn from
Pose g_drawn_pose[2];
float g_drawn_fov[2][4];
bool g_drawn_valid = false;
// 0.6.4: how the frame's camera draws were made for the eyes (corr_from_camera's last call of the frame; vr/eye_frustum.h):
// the views the headset is given follow it
enum EyesWay {
    kWayNone = 0,
    kWayGameFrustum,  // the game's own frustum from each eye's place (stereo; the camera the hook gave the engine)
    kWayEyeFrustum,   // each eye's own frustum and turn (0.6.3's: a camera the hook left as the game had it, Eye test 5)
    kWayGameOwn,      // the game's own picture, nothing done to it (Eye test 4)
};
struct EyesFrame {
    int way = kWayNone;
    bool owned = false;      // the camera the hook gave the engine (its frame: g_frame_centre)
    bool mono = false;       // the game's frustum with no offset: the projection's y sign not known yet
    float fov[4] = {};       // the camera's own frustum (game_frustum_fov)
    Quat to_cam[2];          // each eye's turn against the camera (g_frame_rel_c): the camera's = the eye's * conj
    float offset_cm = 0;     // half the eyes' distance the pictures were drawn apart
    bool flip_x = false, flip_y = false;  // the scene's framebuffer against the picture (the projection's sx, sy < 0)
};
EyesFrame g_eyes_frame;
// the eyes over 10 s (the line "vr: the eyes over 10 s")
long g_eyes_frames[4] = {};
long g_eyes_mono = 0;
long g_eyes_corrected = 0, g_eyes_plain = 0, g_eyes_plain_depth = 0, g_eyes_drawn = 0;
float g_eyes_fov_h = 0, g_eyes_fov_v = 0;

enum Feel { kFeelCombat, kFeelSwing, kFeelTouch, kFeelMenu, kFeelSound };

// the hand that last punched or thwipped, and when: a blow that lands is felt in it
int g_strike_hand = -1;
double g_strike_time = 0;

// Whether that kind of feel is on (the haptics, their strength above 0, and the kind's own option).
bool feel_on(Feel kind) {
    if (!g_settings.haptics || g_settings.haptic_strength <= 0) return false;
    return kind == kFeelCombat  ? g_settings.haptic_combat
           : kind == kFeelSwing ? g_settings.haptic_swing
           : kind == kFeelTouch ? g_settings.haptic_touch
           : kind == kFeelSound ? g_settings.haptic_sound
                                : g_settings.haptic_menu;
}

void haptic(int hand, float strength, float seconds, Feel kind = kFeelMenu) {
    if (g_headset == nullptr || !feel_on(kind)) return;
    const float s = std::clamp(strength * g_settings.haptic_strength, 0.0f, 1.0f);
    g_headset->haptic(hand == 0 ? quest::kLeft : quest::kRight, s, seconds, 0);
}

// A felt clip, as Arkham Shadow's motion combat plays them (the owner's Arkham Knight VR: akvr_combat_tuning.json): full
// strength for `hold` seconds, then fading to nothing over `fade`, sent a frame at a time. A stronger clip takes the
// hand from a weaker one still playing; a weaker one never cuts a stronger short.
struct Clip {
    double start = -1;
    float amp = 0, hold = 0, fade = 0;
    Feel kind = kFeelCombat;
    float at(double now) const {
        if (start < 0) return 0;
        const float t = static_cast<float>(now - start);
        if (t < hold) return amp;
        if (fade > 0 && t < hold + fade) return amp * (1.0f - (t - hold) / fade);
        return 0;
    }
};
Clip g_clip[2];
// 0.6.1: under the clips, what a hand feels steadily this frame (set before clips_frame, 0 when nothing): [0] the touch
// (the hand pushed into a surface: stronger the further, body_state.h touch_strength), [1] the web's pull while the game
// swings him (pulsed, stronger the faster he swings). The strongest of them and the clip playing whose options are on
// is sent: one haptic a hand a frame (a second one would replace the first).
struct Floor {
    float amp = 0;
    Feel kind = kFeelTouch;
};
Floor g_floor[2][4];  // ([2] 0.6.3: the wind of a dive; [3] 0.6.4: the Spider-Sense)
// 0.6.3 the 10 s log: the webs (each hand's lines seen flying, holding, frames a strand was drawn), what was felt
long g_web_shot_n[2] = {}, g_web_held_n[2] = {}, g_strand_frames[2] = {}, g_tugs = 0, g_sound_blows = 0, g_wind_frames = 0;
float g_weights_most = 0;
// the 10 s log: the touch's strength felt (frames above 0, its sum and most), each hand
long g_touch_n[2] = {};
double g_touch_sum[2] = {};
float g_touch_most[2] = {};
long g_tension_frames = 0;
float g_tension_most = 0;

void clip(int hand, double now, float amp, float hold, float fade, Feel kind = kFeelCombat) {
    if (hand < 0 || hand > 1) return;
    Clip& c = g_clip[hand];
    if (c.at(now) > amp) return;
    c.start = now;
    c.amp = amp;
    c.hold = hold;
    c.fade = fade;
    c.kind = kind;
}

// Foveated rendering (0.4.0: the GL layer puts it on the game's scene). Dynamic (the option, on by default): from the
// most the option allows, one level down after each 3 s with no frame missed, one level up (never past the option's)
// as soon as frames are missed while the frame's CPU work is within its time (the graphics chip is what is late, and
// foveation is what helps it). Never below low while dynamic.
int g_fov_level = -1;
double g_fov_window = -1, g_fov_calm_since = 0;
long g_fov_missed_mark = 0;

void update_foveation(const quest::FrameInfo& fi, double now) {
    const int most = std::clamp(g_settings.foveation, 0, 4);
    if (g_fov_level < 0 || !g_settings.foveation_dynamic || most == 0) {
        g_fov_level = most;
        g_fov_window = -1;
    } else if (g_fov_window < 0) {
        g_fov_window = now;
        g_fov_calm_since = now;
        g_fov_missed_mark = g_headset->displays_missed();
    } else if (now - g_fov_window >= 0.5) {
        const long missed = g_headset->displays_missed() - g_fov_missed_mark;
        const double period = 1.0 / std::max(60.0f, g_headset->display_refresh());
        const bool cpu_late = g_headset->last_work_seconds() > period * 0.9;
        const int was = g_fov_level;
        if (missed > 0) {
            if (!cpu_late && g_fov_level < most) g_fov_level++;
            g_fov_calm_since = now;
        } else if (now - g_fov_calm_since >= 3.0) {
            if (g_fov_level > 1) g_fov_level--;
            g_fov_calm_since = now;
        }
        g_fov_level = std::clamp(g_fov_level, 1, most);
        if (g_fov_level != was) {
            TVR_LOG_LIMITED(40, kInfo, "vr: dynamic foveation %d -> %d (%ld frames missed in 0.5 s)", was, g_fov_level,
                            missed);
        }
        g_fov_window = now;
        g_fov_missed_mark = g_headset->displays_missed();
    }
    // each eye's straight-ahead point in its picture (its fields of view are not even about it)
    float focal[2][2] = {};
    const EyesFrame& ef = g_eyes_frame;
    const bool game_frustum = (ef.way == kWayGameFrustum || ef.way == kWayGameOwn) && ef.fov[1] > ef.fov[0] &&
                              ef.fov[2] > ef.fov[3];
    for (int e = 0; e < 2 && game_frustum; e++) {
        // 0.6.4 the game's frustum: the eye's own straight ahead in it (the eye turned against the camera), in the scene
        // framebuffer's orientation (upside down where the projection flips y, mirrored where it flips x)
        const Vec3 d = quest::rotate(ef.to_cam[e], Vec3{0, 0, -1});
        const float l = std::tan(ef.fov[0]), r = std::tan(ef.fov[1]), u = std::tan(ef.fov[2]), dn = std::tan(ef.fov[3]);
        if (!(d.z < -1e-3f)) continue;
        const float fx = (2.0f * (d.x / -d.z) - (r + l)) / (r - l), fy = (2.0f * (d.y / -d.z) - (u + dn)) / (u - dn);
        focal[e][0] = std::clamp(ef.flip_x ? -fx : fx, -1.0f, 1.0f);
        focal[e][1] = std::clamp(ef.flip_y ? -fy : fy, -1.0f, 1.0f);
    }
    for (int e = 0; e < 2 && !game_frustum; e++) {
        const float l = std::tan(fi.fov[e][0]), r = std::tan(fi.fov[e][1]);
        const float u = std::tan(fi.fov[e][2]), d = std::tan(fi.fov[e][3]);
        focal[e][0] = r - l > 0.0f ? -(r + l) / (r - l) : 0.0f;
        focal[e][1] = u - d > 0.0f ? -(u + d) / (u - d) : 0.0f;
    }
    glx::set_foveation(g_fov_level, focal);
}

void clips_frame(double now, double frame_seconds) {
    for (int h = 0; h < 2; h++) {
        Clip& c = g_clip[h];
        float a = c.at(now);
        if (a <= 0.02f) {
            c.start = -1;
            a = 0;
        }
        Feel kind = c.kind;
        if (a > 0 && !feel_on(kind)) a = 0;  // its option off: a floor may still be felt
        for (const Floor& f : g_floor[h]) {
            if (f.amp > a && feel_on(f.kind)) a = f.amp, kind = f.kind;
        }
        if (a <= 0.02f) continue;
        // a little over a frame, so the next frame's update follows on without a gap
        haptic(h, a, static_cast<float>(std::max(0.02, frame_seconds * 1.6)), kind);
    }
}

// 0.6.3 the webs felt, after the owner's GameCube Spider-Man 2 VR (its web-swing.lua): the line's snap out of the
// wrist, the thump as it catches, the tug as it goes taut, its pull in the hand that holds it (what hangs on it in his
// weights: most at the bottom of the arc and in a fast turn; more when the player hauls on it), the snap of letting go.
WebTension g_tension[2];
void web_haptics(const quest::FrameInfo& fi, const MotionEvents& mev, bool play, double now, float dt);
void move_haptics(const MotionEvents& mev, bool play, double now);

void configure_motion() {
    MotionSettings m;
    m.gestures = g_settings.gestures;
    m.head_dodge = g_settings.head_dodge;
    m.palm_counter = g_settings.palm_counter;
    m.swing_steer = g_settings.swing_steer;
    m.swing_style = g_physics_on ? 0 : 1;  // (set again each frame: first person only)
    m.punch_speed = g_settings.punch_speed;
    m.air_flip = g_settings.air_flip;
    m.turn = g_settings.turn;
    m.snap_degrees = g_settings.snap_degrees;
    m.turn_speed = g_settings.turn_speed;
    m.left_handed = g_settings.left_handed;
    m.deadzone = g_settings.deadzone;
    g_motion.configure(m);
}

// The controllers and the body to the game (motion.cpp); in a menu B is Android's back key, which its menus listen for.
MotionEvents gamepad(JNIEnv* env, const quest::FrameInfo& fi, const MotionInput& in) {
    PadOut out;
    const MotionEvents ev = g_motion.update(in, out);
    for (int code = 1; code <= 21; code++) {
        hid(env, code, out.value[code]);
    }
    const bool b = (g_settings.left_handed ? fi.controls.y : fi.controls.b) && game_ready();
    if (in.menus && b && !g_back_down) {
        key(env, true, 4);
        g_back_down = true;
    } else if ((!in.menus || !b) && g_back_down) {
        key(env, false, 4);
        g_back_down = false;
    }
    return ev;
}

// ---------------------------------------------------------------------------------------------------------------
// Poses and matrices

Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 normalize(Vec3 a) {
    const float l = quest::length(a);
    return l > 1e-6f ? a * (1.0f / l) : Vec3{0, 0, 0};
}

// The rotation whose columns are the axes x, y, z (orthonormal).
Quat quat_from_axes(Vec3 x, Vec3 y, Vec3 z) {
    const float m00 = x.x, m11 = y.y, m22 = z.z;
    const float trace = m00 + m11 + m22;
    Quat q;
    if (trace > 0) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (y.z - z.y) / s;
        q.y = (z.x - x.z) / s;
        q.z = (x.y - y.x) / s;
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        q.w = (y.z - z.y) / s;
        q.x = 0.25f * s;
        q.y = (y.x + x.y) / s;
        q.z = (z.x + x.z) / s;
    } else if (m11 > m22) {
        const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        q.w = (z.x - x.z) / s;
        q.x = (y.x + x.y) / s;
        q.y = 0.25f * s;
        q.z = (z.y + y.z) / s;
    } else {
        const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        q.w = (x.y - y.x) / s;
        q.x = (z.x + x.z) / s;
        q.y = (z.y + y.z) / s;
        q.z = 0.25f * s;
    }
    return q;
}

void rotation_of(const Quat& q, float r[3][3]) {
    const float x = q.x, y = q.y, z = q.z, w = q.w;
    r[0][0] = 1 - 2 * (y * y + z * z);
    r[0][1] = 2 * (x * y - z * w);
    r[0][2] = 2 * (x * z + y * w);
    r[1][0] = 2 * (x * y + z * w);
    r[1][1] = 1 - 2 * (x * x + z * z);
    r[1][2] = 2 * (y * z - x * w);
    r[2][0] = 2 * (x * z - y * w);
    r[2][1] = 2 * (y * z + x * w);
    r[2][2] = 1 - 2 * (x * x + y * y);
}

// The eye's pose against the anchor (the head at the recentre, its yaw), tracking's axes.
Pose relative_to_anchor(const Pose& p) {
    const Quat inv = quest::conjugate(quest::yaw_quat(g_anchor_yaw));
    return Pose{quest::rotate(inv, p.position - g_anchor_pos), inv * p.orientation};
}

// The world's up from the game camera's own up (each frame the hook saw it; a camera tipped more than 30 degrees off
// an axis, as in a cinematic's roll, does not vote): one axis and sign in 40 frames and in 90% of all votes.
void learn_world_up() {
    if (!player_head_seen() || g_up_vote_total >= 2000) return;  // in play only, and a check: enough after 2000
    const GameCam gc = engine_camera_game();
    static long s_voted = -1;
    if (!gc.valid || gc.frame < g_frames - 2 || gc.frame == s_voted) return;
    s_voted = gc.frame;
    const float len = std::sqrt(gc.up[0] * gc.up[0] + gc.up[1] * gc.up[1] + gc.up[2] * gc.up[2]);
    if (!(len > 1e-6f) || !std::isfinite(len)) return;
    int a = 0;
    for (int i = 1; i < 3; i++) {
        if (std::fabs(gc.up[i]) > std::fabs(gc.up[a])) a = i;
    }
    if (std::fabs(gc.up[a]) < 0.866f * len) return;
    g_up_votes[a][gc.up[a] > 0 ? 1 : 0]++;
    g_up_vote_total++;
    int best_a = 0, best_s = 0;
    for (int i = 0; i < 3; i++) {
        for (int s = 0; s < 2; s++) {
            if (g_up_votes[i][s] > g_up_votes[best_a][best_s]) {
                best_a = i;
                best_s = s;
            }
        }
    }
    const int v = g_up_votes[best_a][best_s];
    static bool s_told = false;
    if (!s_told && g_up_vote_total >= 120) {
        s_told = true;
        const bool same = best_a == g_up_axis && (best_s == 1) == (g_up_sign > 0);
        if (same) {
            LOGI("vr: the game's world is +Z up, as known (its camera's own up agrees in %d of %d frames of play)", v,
                 g_up_vote_total);
        } else {
            LOGW("vr: the game camera's own up says %c%c up in %d of %d frames of play, against the known +Z: kept +Z "
                 "(its up now %.2f %.2f %.2f)", best_s == 1 ? '+' : '-', "XYZ"[best_a], v, g_up_vote_total,
                 gc.up[0] / len, gc.up[1] / len, gc.up[2] / len);
        }
    }
}

// The matrix that takes a camera draw's clip position to eye `rel`'s (the eye against the anchor, metres, tracking's
// axes; `fov` left, right, up, down in radians): C = P_eye * H^-1 * L * P^-1 (gl_layer.h).
// The game camera's yaw about the world's up (radians, any zero), a turn to the left as the player sees it positive.
bool camera_yaw(const glx::Camera& cam, float& yaw) {
    if (!cam.valid || !g_up_known) return false;
    const int e1 = (g_up_axis + 1) % 3, e2 = (g_up_axis + 2) % 3;
    const float f = cam.forward;
    const float fx = f * cam.view.at(2, e1), fy = f * cam.view.at(2, e2);  // its forward, flat
    if (fx * fx + fy * fy < 0.01f) return false;                         // straight up or down
    if (!g_yaw_sign_known && g_projy_known) {
        // The engine's lookAt (0x7b7ae8) makes the picture's right = forward x up, so a turn to the left raises the
        // angle about the up as the up's sign. The shaders' view says the same: its row 0 times the projection's x
        // sign (decompose took P(0,0) positive; the sign is -forward * the y's) is that right. 0.5.1 took row 0 alone.
        g_yaw_sign = g_up_sign;
        g_yaw_sign_known = true;
        const float sx = -f * g_proj_y;
        const float rx = sx * cam.view.at(0, e1), ry = sx * cam.view.at(0, e2);
        const float seen = (rx * fy - ry * fx) > 0 ? 1.0f : -1.0f;
        LOGI("vr: a turn to the left %s the world's angle about its up (the shaders' view %s)",
             g_yaw_sign > 0 ? "raises" : "lowers", seen == g_yaw_sign ? "agrees" : "DISAGREES: a camera rolled over?");
    }
    if (!g_yaw_sign_known) return false;
    yaw = g_yaw_sign * std::atan2(fy, fx);
    return true;
}

// The game's own camera's yaw: its code's camera. In first person the engine is given the headset's view (the hook,
// engine_camera.h) and the game's own camera is the one the hook kept; otherwise the frame's camera is the game's.
bool game_yaw(const glx::Camera& cam, float& yaw) {
    const OwnedView ov = engine_camera_owned();
    if (!(ov.valid && ov.frame >= g_frames - 2)) return camera_yaw(cam, yaw);
    const GameCam gc = engine_camera_game();
    if (!gc.valid || !g_yaw_sign_known || !g_up_known) return false;
    const int e1 = (g_up_axis + 1) % 3, e2 = (g_up_axis + 2) % 3;
    const float fx = gc.target[e1] - gc.pos[e1], fy = gc.target[e2] - gc.pos[e2];
    const float fu = gc.target[g_up_axis] - gc.pos[g_up_axis];
    const float flat = fx * fx + fy * fy;
    if (!(flat > 0.01f * (flat + fu * fu))) return false;  // straight up or down
    yaw = g_yaw_sign * std::atan2(fy, fx);
    return true;
}

// The room in the game's world in first person: the anchor's forward is the view's own yaw, its up the world's up,
// its right the game camera's right for that forward (camera_yaw learned it: right = sign * (fy, -fx)). The engine
// builds its view from a target and an up made with it, so the view turns as the head does and is never mirrored,
// whichever hand the game's axes are.
struct WorldMap {
    float f[3] = {}, r[3] = {}, u[3] = {};
    bool mirrored = false;  // the world's axes a mirror of the room's (cross products flip)
};

// 0.6.1 the flip (the owner: "hold A to flip, only in the air", as SpidyVR's flips): the room's map to the world turns
// once round about the view's level right (a front or back flip) or its level forward (a roll), about his head, over
// kFlipSeconds, eased in and out. The camera, his arms, the touch and the motion all go through world_map, so the whole
// picture turns as one. Landing or a wall mid-flip finishes it three times as fast.
constexpr double kFlipSeconds = 0.8;
struct Flip {
    int kind = 0;          // 0 none, 1 front, 2 back, 3 roll left, 4 roll right
    double start = 0, speed = 1;
    Vec3 axis_room;        // the turn's axis in the room (anchor) frame, level
    float angle = 0;       // this frame's angle, radians (set once a frame by flip_frame)
    long count = 0;        // flips begun (the log)
} g_flip;

struct ControlCount {      // 0.6.1, the 10 s log
    long a_jumps = 0, finisher_punches = 0, a_prompt_frames = 0, finisher_frames = 0, air_frames = 0;
    bool a_was = false;
    long pull_gestures = 0, fight_frames = 0;
} g_ctl;

void flip_begin(int kind, double now);
void flip_frame(double now, bool in_air);

WorldMap world_map(float own_yaw) {
    WorldMap m;
    const int e1 = (g_up_axis + 1) % 3, e2 = (g_up_axis + 2) % 3;
    const float c = std::cos(own_yaw), sn = std::sin(own_yaw);
    m.f[e1] = c;
    m.f[e2] = g_yaw_sign * sn;
    m.r[e1] = sn;
    m.r[e2] = -g_yaw_sign * c;
    m.u[g_up_axis] = g_up_sign;
    m.mirrored = g_up_sign * g_yaw_sign < 0;  // r = sign(up) * sign(yaw) * (f x u) in the world's own axes
    if (g_flip.kind != 0 && g_flip.angle != 0.0f) {
        // the axis in the world, then each of the map's directions turned about it (Rodrigues). A mirrored map turns
        // the other way in the room, so the angle's sign follows it.
        float k[3];
        const Vec3& a = g_flip.axis_room;
        for (int i = 0; i < 3; i++) k[i] = a.x * m.r[i] + a.y * m.u[i] - a.z * m.f[i];
        const float kl = std::sqrt(k[0] * k[0] + k[1] * k[1] + k[2] * k[2]);
        if (kl > 1e-6f) {
            for (float& v : k) v /= kl;
            const float th = m.mirrored ? -g_flip.angle : g_flip.angle;
            const float cs = std::cos(th), s = std::sin(th);
            const auto turn = [&](float v[3]) {
                const float kv = k[0] * v[0] + k[1] * v[1] + k[2] * v[2];
                const float x[3] = {k[1] * v[2] - k[2] * v[1], k[2] * v[0] - k[0] * v[2], k[0] * v[1] - k[1] * v[0]};
                for (int i = 0; i < 3; i++) v[i] = v[i] * cs + x[i] * s + k[i] * kv * (1.0f - cs);
            };
            turn(m.f);
            turn(m.r);
            turn(m.u);
        }
    }
    return m;
}

void flip_begin(int kind, double now) {
    if (g_flip.kind != 0 || !g_first_person) return;  // one at a time; first person only (the view is his)
    // the axis: the head's level right (a front or back flip) or its level forward (a roll), in the room
    const Quat q = g_frame_rel[0].orientation;
    Vec3 f = quest::rotate(q, Vec3{0, 0, -1});
    f.y = 0;
    const float l = quest::length(f);
    if (l < 1e-3f) return;  // looking straight up or down: no level direction to turn about
    f = f * (1.0f / l);
    const Vec3 right{-f.z, 0.0f, f.x};
    g_flip.kind = kind;
    // front/back: about the level right; side flips: about the level forward (a cartwheel); twirls: about the room's
    // up (a full spin round)
    g_flip.axis_room = kind >= 5 ? Vec3{0.0f, 1.0f, 0.0f} : kind >= 3 ? f : right;
    g_flip.start = now;
    g_flip.speed = 0;  // (the progress, 0..1: flip_frame)
    g_flip.angle = 0;
    g_flip.count++;
    LOGI("vr: a %s (A held in the air)", kind == 1 ? "front flip" : kind == 2 ? "back flip" : kind == 3 ? "side flip to the left"
                                         : kind == 4 ? "side flip to the right" : kind == 5 ? "twirl to the left"
                                         : "twirl to the right");
}

void flip_frame(double now, bool in_air) {
    if (g_flip.kind == 0) return;
    static double s_last = 0;
    const double dt = std::clamp(now - s_last, 0.0, 0.05);
    s_last = now;
    if (now - g_flip.start < 1e-6) return;  // (the frame it began: s_last only)
    g_flip.speed += dt / kFlipSeconds * (in_air ? 1.0 : 3.0);  // the progress; landed or on a wall: three times as fast
    if (g_flip.speed >= 1.0) {
        g_flip.kind = 0;
        g_flip.angle = 0;
        return;
    }
    const double p = g_flip.speed, eased = p * p * (3.0 - 2.0 * p);
    // back flip and roll right turn the view's forward (or up) toward its up (or right): positive; the others negative
    // (a positive turn about the up axis turns the view to the left: a twirl to the left)
    const float sign = g_flip.kind == 2 || g_flip.kind == 4 || g_flip.kind == 5 ? 1.0f : -1.0f;
    g_flip.angle = sign * static_cast<float>(2.0 * quest::kPi * eased);
}

// A room direction (tracking's axes: x right, y up, -z forward, against the anchor) in the world.
void map_dir(const WorldMap& m, Vec3 v, float out[3]) {
    for (int i = 0; i < 3; i++) out[i] = v.x * m.r[i] + v.y * m.u[i] - v.z * m.f[i];
}

// Before the game's step: what the camera hook gives the engine this frame (engine_camera.h). In first person:
//  - B (0.6.0, the view locked to his body): the eyes' centre at his head joint as the step leaves it (the hook reads
//    it, only its vertical bob steadied: CamPlan.head_filter 1), plus the view's rotation times (0.07 up, 0.10
//    forward) m, plus the player's neck movement from the anchor (its neck at the recentre (0, -0.07, +0.10) from the
//    head), 0.4 m at most across, -1.2..+0.4 m up and down (the crouch). Unclamped the eyes move 1:1 with the tracked
//    eyes. The neck camera (fp_body 0): (0.07 up, 0.10 forward) in the body's yaw, no lean.
//  - A4 (0.6.0, the culling field of view): the engine's camera pitched to the middle of the eyes' vertical field (the
//    eyes see further down than up), its frustum the eyes' with 3 degrees to spare every side, the across-angle taken
//    from the eyes' corners as the pitched camera sees them. The eyes' matrices stay exact (g_frame_rel_c is taken
//    against the pitched camera; tools/test_camera.py).
// His body's state (update_body_state, after each step; 0.6.1: body_state.h Move from the game's own state machine): 0
// standing, 1 running, 2 in the air, 3 on a wall, 4 swinging; the IK's whole-body turn and legs follow it
int g_body_state = 0;
float g_body_hspeed = 0, g_body_vspeed = 0;  // m/s, smoothed
// 0.6.1: which way the player's chest faces (body_state.h ChestYaw: the tracking's yaw), once a 3D frame from his head
// (its pitch taken out) and his hands (step_chest); g_chest_rel against the anchor, for the IK (arm_targets:
// Targets.forward). 0.6.0's IK turned his body toward the room's forward (the anchor's): the player turning on his own
// feet never turned his chest ("twisted in half").
ChestYaw g_chest;
float g_chest_rel = 0;
bool g_chest_valid = false;
// 0.6.0: the player's lean this frame (plan_camera): the neck's movement from where the view began, world units, as the
// eyes were moved by it (0.4 m across at most, -1.2..+0.4 m up and down); the IK bends and lowers him by it
float g_frame_lean[3] = {};
bool g_frame_lean_valid = false;

// A4 for any view the hook gives the engine (first person, 0.6.2 a cutscene around him): the engine's camera at the
// eyes' centre, pitched to the middle of their vertical field (g_frame_centre: cam_q), each eye against it
// (g_frame_rel_c: what makes both eyes exact), its frustum the eyes' with the margin every side (plan.fovy, aspect;
// plan.own when usable).
struct EyesPlan {
    Quat head_q;  // the head's turn against the anchor (the left eye's)
    Quat cam_q;   // the engine's camera's (head_q pitched)
    Vec3 centre;  // the eyes' centre against the anchor
};
EyesPlan plan_eyes(CamPlan& plan) {
    EyesPlan ep;
    const Pose& e0 = g_frame_rel[0];
    const Pose& e1 = g_frame_rel[1];
    const Vec3 centre = (e0.position + e1.position) * 0.5f;
    const Quat head_q = e0.orientation;
    // the eyes' frustum corners in the head's frame: their elevations, the pitch between the highest and lowest
    const Quat head_inv = quest::conjugate(head_q);
    Vec3 corner[8];
    float top = -10.0f, bottom = 10.0f;
    for (int e = 0; e < 2; e++) {
        const Quat q = head_inv * g_frame_rel[e].orientation;
        for (int k = 0; k < 4; k++) {
            const Vec3 c{std::tan(g_frame_fov[e][k & 1]), std::tan(g_frame_fov[e][2 + (k >> 1)]), -1.0f};
            corner[4 * e + k] = quest::rotate(q, c);
            const float el = std::atan2(corner[4 * e + k].y, -corner[4 * e + k].z);
            top = std::max(top, el);
            bottom = std::min(bottom, el);
        }
    }
    const float pitch = 0.5f * (top + bottom);
    const Quat pitch_q{std::sin(0.5f * pitch), 0.0f, 0.0f, std::cos(0.5f * pitch)};  // about the head's x
    const Quat cam_q = head_q * pitch_q;
    g_frame_centre = Pose{centre, cam_q};
    const Quat inv = quest::conjugate(cam_q);
    for (int e = 0; e < 2; e++) {
        g_frame_rel_c[e] = Pose{quest::rotate(inv, g_frame_rel[e].position - g_frame_centre.position),
                                inv * g_frame_rel[e].orientation};
    }
    // the frustum
    const Quat to_cam = quest::conjugate(pitch_q);
    float across_tan = 0;
    for (const Vec3& c : corner) {
        const Vec3 cc = quest::rotate(to_cam, c);
        if (cc.z < -1e-3f) across_tan = std::max(across_tan, std::fabs(cc.x) / -cc.z);
    }
    // 0.6.2: 10 degrees to spare (was 3): a quick head turn moves the eyes more than 3 degrees between the step's
    // culling and the picture the compositor shows (the owner's 0.6.1 test: the world's edges coming in late)
    const float margin = 10.0f * quest::kPi / 180.0f, cap = 80.0f * quest::kPi / 180.0f;
    const float h = std::min(std::atan(across_tan) + margin, cap);
    const float v = std::min(0.5f * (top - bottom) + margin, cap);
    plan.fovy = 2.0f * v;
    plan.aspect = std::tan(h) / std::tan(v);
    plan.own = h > margin && v > margin && std::isfinite(pitch);
    ep.head_q = head_q;
    ep.cam_q = cam_q;
    ep.centre = centre;
    return ep;
}

void plan_camera(bool own) {
    CamPlan plan;
    g_frame_lean_valid = false;
    plan.scale = g_settings.world_scale;
    // (on a wall his eyes come within a hand of it; everywhere else the depth's precision is worth more; 8 cm never
    // cuts his own hands: the headset keeps them farther off)
    // 0.6.2 (render): 12 cm in the air and in a swing, where far fronts fill the view and a hand is at the web or out
    // (the depth's step at 300 m: 6.7 cm at 8 cm, 4.5 cm at 12; at 1 km 75 and 50 cm: render report.md task 3)
    plan.near_m = g_body_state == kMoveWall ? 0.04f
                  : (g_body_state == kMoveAir || g_body_state == kMoveSwinging) ? 0.12f : 0.08f;
    // 0.6.2 (render): Detail distance far keeps small things past the clip distance twice as far as the game's camera
    plan.far_reach = g_settings.detail_distance >= 2 ? 2.0f : 1.0f;
    g_frame_owned = false;
    if (own) {
        const EyesPlan ep = plan_eyes(plan);
        const Vec3 centre = ep.centre;
        const Quat head_q = ep.head_q;
        const Quat cam_q = ep.cam_q;
        const WorldMap m = world_map(g_motion.own_yaw());
        map_dir(m, quest::rotate(cam_q, Vec3{0, 0, -1}), plan.forward);
        map_dir(m, quest::rotate(cam_q, Vec3{0, 1, 0}), plan.up);
        std::copy(m.u, m.u + 3, plan.world_up);
        plan.head_filter = 1;
        // B: the eyes from his head joint
        const Vec3 o{0.0f, 0.07f, -0.10f};
        Vec3 eyes = o;
        if (g_settings.fp_body) {
            eyes = quest::rotate(head_q, o);
            Vec3 neck = centre - eyes + o;
            const float across = std::sqrt(neck.x * neck.x + neck.z * neck.z);
            if (across > 0.4f) {
                neck.x *= 0.4f / across;
                neck.z *= 0.4f / across;
            }
            neck.y = std::min(std::max(neck.y, -1.2f), 0.4f);
            eyes = eyes + neck;
            float lw[3];
            map_dir(m, neck, lw);
            for (int i = 0; i < 3; i++) g_frame_lean[i] = lw[i] * plan.scale;
            g_frame_lean_valid = std::isfinite(lw[0]) && std::isfinite(lw[1]) && std::isfinite(lw[2]);
        }
        float l[3];
        map_dir(m, eyes, l);
        const float sc = plan.scale;
        for (int i = 0; i < 3; i++) plan.offset[i] = l[i] * sc;
        // (A4: the frustum, plan_eyes)
        // the web leaves the shooter under the wrist of a hand his arm follows (last frame's IK)
        const glx::skin::Status ik = glx::skin::status();
        for (int hd = 0; hd < 2; hd++) {
            const HandInput& hi = g_frame_hand[hd];
            if (!hi.valid || !ik.posed[hd]) continue;
            Vec3 wrist, fingers, back;
            glove_frame(relative_to_anchor(hi.grip), hd == 0, wrist, fingers, back);
            float d[3];
            map_dir(m, web_shooter(wrist, fingers, back) - g_frame_centre.position, d);
            for (int i = 0; i < 3; i++) plan.web_offset[hd][i] = d[i] * sc;
            plan.web[hd] = true;
        }
        // the HUD panel's plane from the eyes (last frame's place), for the game's world markers
        if (g_hud_last_valid && g_hud_last_w > 0 && g_hud_last_h > 0) {
            const Pose hp = relative_to_anchor(g_hud_last);
            float c[3], rx[3], dn[3], nz[3];
            map_dir(m, hp.position - g_frame_centre.position, c);
            map_dir(m, quest::rotate(hp.orientation, Vec3{1, 0, 0}), rx);
            map_dir(m, quest::rotate(hp.orientation, Vec3{0, -1, 0}), dn);
            map_dir(m, quest::rotate(hp.orientation, Vec3{0, 0, -1}), nz);
            for (int i = 0; i < 3; i++) {
                plan.hud.centre[i] = c[i] * sc;
                plan.hud.right[i] = rx[i];
                plan.hud.down[i] = dn[i];
                plan.hud.normal[i] = nz[i];
            }
            plan.hud.half_w = 0.5f * g_hud_last_w * sc;
            plan.hud.half_h = 0.5f * g_hud_last_h * sc;
            plan.hud.screen_w = glx::game_width();
            plan.hud.screen_h = glx::game_height();
            plan.hud.valid = plan.hud.screen_w > 0 && plan.hud.screen_h > 0;
        }
    }
    engine_camera_plan(plan, g_frames);
}

// 0.6.2 a cutscene around him (option "cutscenes" 0): the engine's camera hung at the cutscene's own (engine_camera.cpp
// maps the room with this step's camera: its levelled basis, or its whole one with Keep the horizon level off), A4's
// frustum and eyes (both exact, the culling where he looks: no black sky), the head's turn and place from where he faced
// and stood as it began (kCineReach at most), the game's own near plane. Nothing of first person: no IK, his head shown,
// no web from the hand, no aims.
void plan_cutscene() {
    CamPlan plan;
    g_frame_lean_valid = false;
    g_frame_owned = false;
    plan.scale = g_settings.world_scale;
    plan.near_m = 0.10f;  // the game's own (CameraNear 10 units): nothing comes up to a cutscene's camera
    const EyesPlan ep = plan_eyes(plan);
    if (!g_cine_origin_set) {
        g_cine_yaw0 = quest::tracking_yaw(ep.head_q);
        g_cine_pos0 = ep.centre;
        g_cine_origin_set = true;
        LOGI("vr: the cutscene around him: its camera ahead of where he faces now (%.0f deg from the recentred forward)",
             g_cine_yaw0 * 57.29578f);
    }
    const Quat to_start = quest::conjugate(quest::yaw_quat(g_cine_yaw0));
    const auto put = [](Vec3 v, float out[3]) {
        out[0] = v.x;
        out[1] = v.y;
        out[2] = v.z;
    };
    put(quest::rotate(to_start, quest::rotate(ep.cam_q, Vec3{0, 0, -1})), plan.room_forward);
    put(quest::rotate(to_start, quest::rotate(ep.cam_q, Vec3{0, 1, 0})), plan.room_up);
    Vec3 off = quest::rotate(to_start, ep.centre - g_cine_pos0);
    const float reach = quest::length(off);
    if (reach > kCineReach) off = off * (kCineReach / reach);
    put(off, plan.room_offset);
    plan.at_game_camera = true;
    plan.level = g_settings.level_horizon;
    plan.mirror = g_up_sign * (g_yaw_sign_known ? g_yaw_sign : g_up_sign);  // (as the world map: 1, the engine's own)
    plan.world_up[0] = plan.world_up[1] = plan.world_up[2] = 0;
    plan.world_up[g_up_axis] = g_up_sign;
    // the HUD panel from the eyes in the same room axes (the game's world markers, if a cutscene shows any)
    if (g_hud_last_valid && g_hud_last_w > 0 && g_hud_last_h > 0) {
        const Pose hp = relative_to_anchor(g_hud_last);
        const float sc = plan.scale;
        put(quest::rotate(to_start, hp.position - ep.centre) * sc, plan.hud_room_centre);
        put(quest::rotate(to_start, quest::rotate(hp.orientation, Vec3{1, 0, 0})), plan.hud_room_right);
        put(quest::rotate(to_start, quest::rotate(hp.orientation, Vec3{0, -1, 0})), plan.hud_room_down);
        put(quest::rotate(to_start, quest::rotate(hp.orientation, Vec3{0, 0, -1})), plan.hud_room_normal);
        plan.hud.half_w = 0.5f * g_hud_last_w * sc;
        plan.hud.half_h = 0.5f * g_hud_last_h * sc;
        plan.hud.screen_w = glx::game_width();
        plan.hud.screen_h = glx::game_height();
        plan.hud.valid = plan.hud.screen_w > 0 && plan.hud.screen_h > 0;
    }
    engine_camera_plan(plan, g_frames);
}

// 0.6.0 motion combat: each hand's line (motion.cpp MotionEvents.aim, absolute tracking space) to the game's target
// pick (game_events.h combat_aim): the start from the eyes' centre and the direction, in the world, as web_offset is.
void plan_aim(const MotionEvents& mev, bool own) {
    CombatAim aim[2];
    if (own) {
        const WorldMap m = world_map(g_motion.own_yaw());
        const float sc = g_settings.world_scale;
        const Quat inv = quest::conjugate(quest::yaw_quat(g_anchor_yaw));
        for (int h = 0; h < 2; h++) {
            const AimLine& a = mev.aim[h];
            if (a.kind == kAimNone) continue;
            float o[3], d[3];
            map_dir(m, quest::rotate(inv, a.origin - g_anchor_pos) - g_frame_centre.position, o);
            map_dir(m, quest::rotate(inv, a.dir), d);
            aim[h].kind = a.kind;
            for (int i = 0; i < 3; i++) {
                aim[h].from_eye[i] = o[i] * sc;
                aim[h].dir[i] = d[i];
            }
        }
    }
    combat_aim(aim, g_frames);
}
int g_web_pull_hand = -1;       // 0.6.3: the hand that yanked itself up on a web, and until when it pulls
double g_web_pull_until = -1;
int g_last_swing_hand = -1;

// The camera's leveled frame (its yaw kept, its pitch and roll taken out) against its own: rows are the leveled axes
// in the camera's view axes. Identity until the world's up is known, or with level_horizon off.
Mat4 leveling(const glx::Camera& cam, bool force) {
    Mat4 l = Mat4::identity();
    if (!(g_settings.level_horizon || force) || !g_up_known) return l;
    Vec3 axes[3];
    for (int i = 0; i < 3; i++) {
        axes[i] = {cam.view.at(i, 0), cam.view.at(i, 1), cam.view.at(i, 2)};
    }
    Vec3 up{0, 0, 0};
    (g_up_axis == 0 ? up.x : g_up_axis == 1 ? up.y : up.z) = g_up_sign;
    const Vec3 rx = normalize(axes[0] - up * dot(axes[0], up));
    if (quest::length(rx) < 0.5f) return l;
    const Vec3 ry = dot(axes[1], up) >= 0 ? up : up * -1.0f;
    // z as the camera's own z is to x and y (its view may be either handed)
    const float hand = dot(cross(axes[0], axes[1]), axes[2]) >= 0 ? 1.0f : -1.0f;
    const Vec3 rz = cross(rx, ry) * hand;
    const Vec3 ref[3] = {rx, ry, rz};
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            l.at(i, j) = dot(ref[i], axes[j]);
        }
    }
    return l;
}

// The matrix that takes a camera draw's clip position to eye `rel`'s (`fov` left, right, up, down in radians):
// C = P_eye * H^-1 * L * P^-1 (gl_layer.h). H is the eye in the camera's view (metres, tracking's axes): against the
// anchor in third person, where L levels the game's camera (the Level horizon option); against the eyes' centre in
// first person, where the camera IS the eyes' centre (owned: no L).
// 0.6.0: P_eye * H^-1 alone, the camera's (levelled) view space to eye `rel`'s clip space (smoother motion's base).
Mat4 eye_from_base(const glx::Camera& cam, const Pose& rel, const float fov[4]) {
    const Mat4& p = cam.projection;
    const float f = cam.forward;
    // H: in the view axes decompose split off (x = sx * right, y = sy * up, z = sx * sy * back: a rotation, with the
    // projection's x and y signs sx, sy taken out of P; sx * sy = -forward). sy is the game's projection's y
    // (learn_projection_y); 0.5.1 took (1, 1, -forward) always, which mirrors the eyes' offsets and turns up and down
    // when the game's projection flips y.
    const float sy = g_proj_y, sx = -f * g_proj_y;
    float r[3][3];
    rotation_of(rel.orientation, r);
    const float d[3] = {sx, sy, -f};
    const float scale = g_settings.world_scale;
    const float t[3] = {d[0] * rel.position.x * scale, d[1] * rel.position.y * scale, d[2] * rel.position.z * scale};
    float rv[3][3];
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            rv[i][j] = d[i] * r[i][j] * d[j];
        }
    }
    Mat4 h_inv = Mat4::identity();
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            h_inv.at(i, j) = rv[j][i];
        }
        h_inv.at(i, 3) = -(rv[0][i] * t[0] + rv[1][i] * t[1] + rv[2][i] * t[2]);
    }
    // P_eye: the game's depth rows, the eye's field of view for x and y, in the game's clip convention (its x and y
    // signs): x_clip = 2/(tr-tl) x' + sy (tr+tl)/(tr-tl) z', y_clip = 2/(tu-td) y' + sx (tu+td)/(tu-td) z', times |w|
    Mat4 pe = p;
    const float sw = std::fabs(p.at(3, 2));
    const float tl = std::tan(fov[0]), tr = std::tan(fov[1]), tu = std::tan(fov[2]), td = std::tan(fov[3]);
    pe.at(0, 0) = sw * 2.0f / (tr - tl);
    pe.at(0, 1) = 0;
    pe.at(0, 2) = sy * sw * (tr + tl) / (tr - tl);
    pe.at(0, 3) = 0;
    pe.at(1, 0) = 0;
    pe.at(1, 1) = sw * 2.0f / (tu - td);
    pe.at(1, 2) = sx * sw * (tu + td) / (tu - td);
    pe.at(1, 3) = 0;
    return pe * h_inv;
}

Mat4 eye_correction(const glx::Camera& cam, const Pose& rel, const float fov[4], bool owned) {
    Mat4 p_inv;
    if (!invert(cam.projection, p_inv)) {
        return Mat4::identity();
    }
    if (owned) return eye_from_base(cam, rel, fov) * p_inv;
    return eye_from_base(cam, rel, fov) * leveling(cam, false) * p_inv;
}

// The window depth the game's projection gives a point `metres` straight ahead.
float window_depth(const glx::Camera& cam, float metres) {
    const Mat4& p = cam.projection;
    const float vz = cam.forward * metres * g_settings.world_scale;
    const float w = p.at(3, 2) * vz + p.at(3, 3);
    if (std::fabs(w) < 1e-9f) return 1.0f;
    return 0.5f * (p.at(2, 2) * vz + p.at(2, 3)) / w + 0.5f;
}

// The camera's place in the world (its view's inverse).
void camera_position(const glx::Camera& cam, float out[3]) {
    for (int i = 0; i < 3; i++) {
        out[i] = -(cam.view.at(0, i) * cam.view.at(0, 3) + cam.view.at(1, i) * cam.view.at(1, 3) +
                   cam.view.at(2, i) * cam.view.at(2, 3));
    }
}

// The game's projection's y sign (g_proj_y) from a camera the shaders showed and the hook knows: the one it gave the
// engine (first person) or the game's own, the same place (5 cm) and forward (within 8 degrees). decompose made
// P(1,1) positive, so the view's row 1 is the camera's up times the sign. 30 frames, 90% of the votes.
void learn_projection_y(const glx::Camera& cam) {
    if (g_projy_known || !cam.valid) return;
    float at[3];
    camera_position(cam, at);
    const float tol = 0.05f * g_settings.world_scale;
    float fwd[3], up[3];
    bool have = false;
    const OwnedView ov = engine_camera_owned();
    const GameCam gc = engine_camera_game();
    if (ov.valid && ov.frame >= g_frames - 2 && std::fabs(at[0] - ov.eye[0]) < tol &&
        std::fabs(at[1] - ov.eye[1]) < tol && std::fabs(at[2] - ov.eye[2]) < tol) {
        std::copy(ov.forward, ov.forward + 3, fwd);
        std::copy(ov.up, ov.up + 3, up);
        have = true;
    } else if (gc.valid && gc.frame >= g_frames - 2 && std::fabs(at[0] - gc.pos[0]) < tol &&
               std::fabs(at[1] - gc.pos[1]) < tol && std::fabs(at[2] - gc.pos[2]) < tol) {
        for (int i = 0; i < 3; i++) {
            fwd[i] = gc.target[i] - gc.pos[i];
            up[i] = gc.up[i];
        }
        have = true;
    }
    if (!have) return;
    const auto unit = [](float v[3]) {
        const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (!(l > 1e-6f) || !std::isfinite(l)) return false;
        for (int i = 0; i < 3; i++) v[i] /= l;
        return true;
    };
    if (!unit(fwd)) return;
    const float k = up[0] * fwd[0] + up[1] * fwd[1] + up[2] * fwd[2];
    for (int i = 0; i < 3; i++) up[i] -= k * fwd[i];  // the lookAt's own up: square to the forward
    if (!unit(up)) return;
    float seen_f = 0, seen_u = 0;
    for (int i = 0; i < 3; i++) {
        seen_f += cam.forward * cam.view.at(2, i) * fwd[i];
        seen_u += cam.view.at(1, i) * up[i];
    }
    if (seen_f < 0.99f || std::fabs(seen_u) < 0.95f) return;  // not that camera, or caught mid-change
    g_projy_votes[seen_u > 0 ? 1 : 0]++;
    const int yes = g_projy_votes[0], no = g_projy_votes[1], total = yes + no;
    const int best = std::max(yes, no);
    if (best >= 30 && best * 10 >= total * 9) {
        g_proj_y = no >= yes ? 1.0f : -1.0f;
        g_projy_known = true;
        const float sx = -cam.forward * g_proj_y;
        LOGI("vr: the game's projection %s y (its view looks along %cZ; %d of %d frames)%s",
             g_proj_y < 0 ? "flips" : "keeps", cam.forward > 0 ? '+' : '-', best, total,
             sx < 0 ? "; it flips x too (the eyes' matrices keep it)" : "");
    }
}

// Spider-Man's own arms (gl/skin_ik): the player's hands in the game's world, first person only. A point of the room
// p (metres against the anchor, tracking's axes) is the eyes' centre the engine was given plus the room's offset from
// the tracked eyes' centre, turned into the world (world_map): what the player sees of his hands is where theirs are.
// 0.6.0: how arm_targets put the room into the world this frame (its inverse takes his posed limbs back into the room,
// for the hand touch: overlay_body)
struct ArmSpace {
    bool valid = false;
    float eye[3] = {};
    WorldMap m;
    float scale = 100;
    Vec3 centre;
    Vec3 anchor_pos;
    float anchor_yaw = 0;
    long frame = -1;  // the frame it was taken in (g_frames)
};
ArmSpace g_arm_space;

void arm_targets(const OwnedView* ov) {
    glx::skin::Targets t;
    g_arm_space.valid = false;
    if (ov == nullptr) {
        glx::skin::set_targets(t);
        g_last_targets = t;
        return;
    }
    const WorldMap m = world_map(g_motion.own_yaw());
    const float scale = g_settings.world_scale;
    const Vec3 c = g_frame_centre.position;
    g_arm_space.valid = scale > 1e-3f;
    std::copy(ov->eye, ov->eye + 3, g_arm_space.eye);
    g_arm_space.m = m;
    g_arm_space.scale = scale;
    g_arm_space.centre = c;
    g_arm_space.anchor_pos = g_anchor_pos;
    g_arm_space.anchor_yaw = g_anchor_yaw;
    g_arm_space.frame = g_frames;
    const auto point = [&](Vec3 p, float out[3]) {
        float d[3];
        map_dir(m, p - c, d);
        for (int i = 0; i < 3; i++) out[i] = ov->eye[i] + d[i] * scale;
    };
    const auto direction = [&](Vec3 d, float out[3]) {
        map_dir(m, d, out);
        const float len = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
        for (int i = 0; i < 3; i++) out[i] = len > 1e-9f ? out[i] / len : 0.0f;
    };
    t.on = true;
    t.scale = scale;
    std::copy(ov->head, ov->head + 3, t.head);
    std::copy(m.u, m.u + 3, t.up);
    std::copy(m.r, m.r + 3, t.right);
    // 0.6.1: his body turns toward the player's chest (step_chest), not toward the room's forward
    if (g_chest_valid) {
        direction(Vec3{-std::sin(g_chest_rel), 0.0f, -std::cos(g_chest_rel)}, t.forward);
        direction(Vec3{std::cos(g_chest_rel), 0.0f, -std::sin(g_chest_rel)}, t.side);  // his right: he faces the chest's
    } else {
        std::copy(m.f, m.f + 3, t.forward);
        std::copy(m.r, m.r + 3, t.side);
    }
    t.mirrored = m.mirrored;
    // the player's neck: 7 cm under the eyes and 8 cm behind them
    point(Vec3{c.x, c.y - 0.07f, c.z + 0.08f}, t.neck);
    t.neck_valid = true;
    // 0.5.3: his own skeleton's arms (they name the mesh's elbows and shoulders) and his head hidden
    for (int s = 0; s < 2; s++) {
        ArmJoints j;
        t.joints_valid[s] = player_arm_joints(s, j);
        if (!t.joints_valid[s]) continue;
        std::copy(j.shoulder, j.shoulder + 3, t.shoulder[s]);
        std::copy(j.elbow, j.elbow + 3, t.elbow[s]);
        std::copy(j.wrist, j.wrist + 3, t.wrist[s]);
    }
    t.hide_head = true;
    // the whole body: what he is doing (0.6.1: the game's own state, body_state.h Move; the turn toward the chest, the
    // legs) and the player's lean and crouch
    t.body_state = g_body_state;
    t.body_follow = g_settings.fp_body != 0;  // the neck camera: his body the game's, only his head hidden
    t.lean_valid = g_frame_lean_valid && g_settings.fp_body != 0;
    std::copy(g_frame_lean, g_frame_lean + 3, t.lean);
    for (int h = 0; h < 2; h++) {
        const HandInput& hi = g_frame_hand[h];
        glx::skin::Hand& out = t.hand[h];
        // the neck camera (option fp_body 0): his arms stay the game's
        out.valid = g_frame_hands_valid && hi.valid && g_settings.fp_body != 0;
        if (!hi.valid) continue;
        Vec3 wrist, fingers, back;
        glove_frame(relative_to_anchor(hi.grip), h == 0, wrist, fingers, back);
        point(wrist, out.wrist);
        direction(fingers, out.fingers);
        direction(back, out.back);
        std::copy(hi.curl, hi.curl + 5, out.curl);
    }
    glx::skin::set_targets(t);
    g_last_targets = t;
}

// 0.6.0 the city's people (civilians.h): the view and the player's hands in the game's world, as arm_targets puts his
// arms there (the palm 7 cm on from the wrist toward the fingers, the web's own point). Inactive unless this frame's
// view is the one the hook gave the engine and the game is not holding its play.
CivInput civ_input(double now) {
    CivInput in;
    const OwnedView ov = engine_camera_owned();
    if (!g_frame_3d || !g_first_person || !g_frame_owned || !ov.valid || ov.frame != g_frames ||
        engine_camera_play_held()) {
        return in;
    }
    const WorldMap m = world_map(g_motion.own_yaw());
    const float scale = g_settings.world_scale;
    const Vec3 c = g_frame_centre.position;
    const auto direction = [&](Vec3 d, float out[3]) {
        map_dir(m, d, out);
        const float len = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
        for (int i = 0; i < 3; i++) out[i] = len > 1e-9f ? out[i] / len : 0.0f;
    };
    in.active = true;
    in.now = now;
    in.scale = scale;
    std::copy(ov.eye, ov.eye + 3, in.eye);
    std::copy(ov.forward, ov.forward + 3, in.forward);
    std::copy(m.u, m.u + 3, in.up);
    std::copy(ov.player, ov.player + 3, in.player);
    for (int h = 0; h < 2; h++) {
        const HandInput& hi = g_frame_hand[h];
        CivHand& out = in.hand[h];
        if (!g_frame_hands_valid || !hi.valid) continue;
        Vec3 wrist, fingers, back;
        glove_frame(relative_to_anchor(hi.grip), h == 0, wrist, fingers, back);
        float d[3];
        map_dir(m, wrist + fingers * 0.07f - c, d);
        for (int i = 0; i < 3; i++) out.palm[i] = ov.eye[i] + d[i] * scale;
        direction(fingers, out.fingers);
        direction(back, out.back);
        std::copy(hi.curl, hi.curl + 5, out.curl);
        out.valid = true;
    }
    return in;
}

// Is `cam` the view the hook gave the engine (this frame's or, before the step, the last one's)? `matched`: that view,
// its eye the place `cam` was built at.
bool camera_owned(const glx::Camera& cam, OwnedView& matched) {
    const OwnedView ov = engine_camera_owned();
    matched = ov;
    // (0.6.2: a cutscene around him too: the view hung at the cutscene's camera)
    if (!((g_first_person || g_cine_3d) && ov.valid && ov.frame >= g_frames - 1)) return false;
    float at[3];
    camera_position(cam, at);
    const auto near = [&](const float e[3]) {
        const float dx = at[0] - e[0], dy = at[1] - e[1], dz = at[2] - e[2];
        return std::sqrt(dx * dx + dy * dy + dz * dz) < 0.05f * g_settings.world_scale;
    };
    if (near(ov.eye)) return true;
    // a pass drawn from an earlier build of this frame (the head a step older): the same view, another place
    for (int i = 0; i < ov.eye_count; i++) {
        if (near(ov.eyes[i])) {
            std::copy(ov.eyes[i], ov.eyes[i] + 3, matched.eye);
            return true;
        }
    }
    return false;
}

// 0.6.0 smoother motion: what this frame's scene was drawn from (space_warp.h WarpView): the camera's view space (first
// person: the eyes' centre; third person: the anchor, the view levelled as the eyes see it), each eye's clip space
// from it, and the depth range.
// 0.6.0: his posed limbs this frame (gl/skin_ik body_limbs: world capsules, the same parts in the same order every
// frame) for SpaceWarp: the pixels of his arms and legs move as they do, not as the world behind them. Empty when his
// body was not posed (third person, the neck camera, a cutscene): the warp then moves him with the world.
// 0.6.0: his posed limbs (gl/skin_ik body_limbs) back in the room (tracking, metres), for the hand touch: what the
// depth shows there is his own arm, trunk or leg, not a wall. Arm_targets' mapping undone: a world point w is
// eye + map_dir(m, p - centre) * scale for the room point p (against the anchor). His hands are left out: the touch
// has its own, as it left them.
int overlay_body(BodyCapsule* out, int max) {
    const ArmSpace& a = g_arm_space;
    if (!a.valid || !g_first_person) return 0;
    float pa[kWarpLimbs][3], pb[kWarpLimbs][3], r[kWarpLimbs];
    const int n = glx::skin::body_limbs(pa, pb, r, kWarpLimbs);
    const Quat yaw = quest::yaw_quat(a.anchor_yaw);
    const auto room = [&](const float w[3]) {
        float d[3];
        for (int i = 0; i < 3; i++) d[i] = (w[i] - a.eye[i]) / a.scale;
        const Vec3 v{d[0] * a.m.r[0] + d[1] * a.m.r[1] + d[2] * a.m.r[2],
                     d[0] * a.m.u[0] + d[1] * a.m.u[1] + d[2] * a.m.u[2],
                     -(d[0] * a.m.f[0] + d[1] * a.m.f[1] + d[2] * a.m.f[2])};
        return a.anchor_pos + quest::rotate(yaw, a.centre + v);
    };
    int k = 0;
    for (int i = 0; i < n && i < kWarpLimbs && k < max; i++) {
        if (i == 4 || i == 5) continue;  // his hands (skin_ik.h: upper arms, forearms, hands, thighs, shins, torso)
        const Vec3 A = room(pa[i]), B = room(pb[i]);
        const float rad = r[i] / a.scale;
        if (!(std::isfinite(A.x + A.y + A.z + B.x + B.y + B.z + rad) && rad > 0 && rad < 0.5f)) continue;
        out[k].a = A;
        out[k].b = B;
        out[k].r = rad;
        k++;
    }
    return k;
}

// 0.6.0: the room in the game's world this frame, for the hand touch (overlay.h WorldFromRoom): arm_targets' own map,
// world = eye + scale * M * (R_yaw^T (p - anchor) - centre), M's columns the world's right, up and back (map_dir). Only
// in first person and for this frame's arm space (overlay_body undoes the same map).
WorldFromRoom overlay_world() {
    WorldFromRoom w;
    const ArmSpace& a = g_arm_space;
    if (!a.valid || !g_first_person || a.frame != g_frames || !(a.scale > 1e-3f)) return w;
    float M[3][3];
    for (int i = 0; i < 3; i++) {
        M[i][0] = a.m.r[i];
        M[i][1] = a.m.u[i];
        M[i][2] = -a.m.f[i];
    }
    const Quat yaw = quest::yaw_quat(a.anchor_yaw);
    float R[3][3];
    for (int j = 0; j < 3; j++) {
        const Vec3 e = quest::rotate(yaw, Vec3{j == 0 ? 1.0f : 0.0f, j == 1 ? 1.0f : 0.0f, j == 2 ? 1.0f : 0.0f});
        R[0][j] = e.x, R[1][j] = e.y, R[2][j] = e.z;
    }
    const float A[3] = {a.anchor_pos.x, a.anchor_pos.y, a.anchor_pos.z};
    const float C[3] = {a.centre.x, a.centre.y, a.centre.z};
    for (int i = 0; i < 3; i++) {
        float mc = 0, la = 0;
        for (int k = 0; k < 3; k++) {
            float v = 0;
            for (int j = 0; j < 3; j++) v += M[i][j] * R[k][j];  // (M R^T)[i][k]
            w.lin[3 * i + k] = a.scale * v;
            mc += M[i][k] * C[k];
        }
        for (int k = 0; k < 3; k++) la += w.lin[3 * i + k] * A[k];
        w.t[i] = a.eye[i] - a.scale * mc - la;
    }
    w.scale = a.scale;
    bool ok = std::isfinite(w.scale);
    for (float v : w.lin) ok = ok && std::isfinite(v);
    for (float v : w.t) ok = ok && std::isfinite(v);
    w.valid = ok;
    return w;
}

WarpBody warp_body() {
    WarpBody b;
    float a[kWarpLimbs][3], e[kWarpLimbs][3], r[kWarpLimbs];
    const int n = glx::skin::body_limbs(a, e, r, kWarpLimbs);
    if (n <= 0 || n > kWarpLimbs) return b;
    for (int i = 0; i < n; i++) {
        WarpLimb& l = b.limb[i];
        for (int k = 0; k < 3; k++) {
            l.a[k] = a[i][k];
            l.b[k] = e[i][k];
        }
        l.radius = r[i];
        if (!(std::isfinite(l.a[0] + l.a[1] + l.a[2] + l.b[0] + l.b[1] + l.b[2] + l.radius) && l.radius > 0)) return WarpBody{};
    }
    b.count = n;
    b.valid = true;
    return b;
}

WarpView warp_view(const glx::Camera& cam) {
    WarpView v;
    if (!cam.valid) return v;
    OwnedView matched;
    const bool owned = camera_owned(cam, matched);
    const Mat4& p = cam.projection;
    // the distances window depth 0 and 1 stand for (the game's units along the view, to metres)
    const float f = cam.forward, sc = g_settings.world_scale;
    const float dn = p.at(2, 2) + p.at(3, 2), df = p.at(2, 2) - p.at(3, 2);
    if (std::fabs(dn) < 1e-9f || std::fabs(df) < 1e-9f || !(sc > 0)) return v;
    const float zn = -(p.at(2, 3) + p.at(3, 3)) / dn, zf = (p.at(3, 3) - p.at(2, 3)) / df;
    v.near_m = zn / (f * sc);
    v.far_m = zf / (f * sc);
    if (!(v.near_m > 0) || !(v.far_m > v.near_m) || !std::isfinite(v.far_m)) return v;
    v.world_to_base = owned ? cam.view : leveling(cam, false) * cam.view;
    // (0.6.4: as corr_from_camera drew the eyes: the game's own frustum from each eye's place, or each eye's own)
    float game_fov[4];
    const bool game_way = owned && g_settings.eye_test != 5 && g_eyes_frame.way == kWayGameFrustum &&
                          game_frustum_fov(p, f, g_proj_y, game_fov);
    for (int e = 0; e < 2; e++) {
        if (game_way) {
            const Vec3 o = g_eyes_frame.mono ? Vec3{0, 0, 0} : g_frame_rel_c[e].position;
            const float off[3] = {o.x, o.y, o.z};
            v.base_to_clip[e] = game_frustum_eye(p, f, g_proj_y, off, sc);
            continue;
        }
        v.base_to_clip[e] = owned ? eye_from_base(cam, g_frame_rel_c[e], g_frame_fov[e])
                                  : eye_from_base(cam, g_frame_rel[e], g_frame_fov[e]);
    }
    const float sy = g_proj_y, sx = -f * g_proj_y;
    v.axis[0] = sx;
    v.axis[1] = sy;
    v.axis[2] = -f;
    v.base = owned ? g_frame_centre : Pose{};
    v.scale = sc;
    v.flipped = g_proj_y < 0;
    v.kind = owned ? (matched.at_game_camera ? 2 : 1) : 0;  // (0.6.2: a cutscene around him is its own kind)
    v.anchor = g_anchor_serial;
    v.anchor_pose = Pose{g_anchor_pos, quest::yaw_quat(g_anchor_yaw)};
    v.frame = g_frames;
    v.valid = true;
    return v;
}

// The matrices again from the frame's own camera, the moment the GL layer sees it (gl_layer.h set_corr_source).
// First person when it is the view the hook gave the engine (this frame's or, before the step, the last one's);
// a camera the hook left as the game had it (a cutscene's) is shown as third person.
bool corr_from_camera(const glx::Camera& cam, Mat4 corr[2]) {
    if (!g_frame_3d) {
        glx::skin::set_targets(glx::skin::Targets{});
        g_last_targets = glx::skin::Targets{};
        return false;
    }
    OwnedView matched;
    const bool owned = camera_owned(cam, matched);
    g_frame_owned = owned;
    // his own arms and his head hidden in first person only; 0.6.2 a cutscene around him has his body as the game
    // animates it (no IK, his head seen: the eyes are not in his head), no fade at the eyes
    const bool his_eyes = owned && g_first_person && !matched.at_game_camera;
    arm_targets(his_eyes ? &matched : nullptr);
    // 0.6.4: the camera the hook gave the engine: each eye the game's own frustum from the eye's place (vr/eye_frustum.h;
    // the headset turns the pictures to the eyes, drawn_views). A camera the hook left as the game had it (third person,
    // a far shot), or Eye test 5: each eye's own frustum and turn (0.6.3's way).
    EyesFrame ef;
    ef.owned = owned;
    const bool fov_ok = owned && game_frustum_fov(cam.projection, cam.forward, g_proj_y, ef.fov);
    bool game_way = fov_ok && g_settings.eye_test != 5;
    for (int e = 0; e < 2 && game_way; e++) {
        // (until the projection's y sign is known, no offset: the eyes would be swapped, the picture is the game's)
        const Vec3 o = g_projy_known ? g_frame_rel_c[e].position : Vec3{0, 0, 0};
        const float off[3] = {o.x, o.y, o.z};
        game_way = game_frustum_correction(cam.projection, cam.forward, g_proj_y, off, g_settings.world_scale, corr[e]);
    }
    if (!game_way) {
        for (int e = 0; e < 2; e++) {
            corr[e] = owned ? eye_correction(cam, g_frame_rel_c[e], g_frame_fov[e], true)
                            : eye_correction(cam, g_frame_rel[e], g_frame_fov[e], false);
        }
    }
    for (int e = 0; e < 2; e++) ef.to_cam[e] = g_frame_rel_c[e].orientation;
    ef.flip_x = -cam.forward * g_proj_y < 0;
    ef.flip_y = g_proj_y < 0;
    ef.way = g_settings.eye_test == 4 ? kWayGameOwn : game_way ? kWayGameFrustum : kWayEyeFrustum;
    ef.mono = game_way && !g_projy_known;
    ef.offset_cm = ef.mono ? 0.0f
                           : 50.0f * quest::length((owned ? g_frame_rel_c[1].position - g_frame_rel_c[0].position
                                                          : g_frame_rel[1].position - g_frame_rel[0].position));
    if (!fov_ok) ef.fov[0] = ef.fov[1] = ef.fov[2] = ef.fov[3] = 0;
    g_eyes_frame = ef;
    // 0.6.3 the eyes' test (Support): one view for both eyes, or the game's own picture with nothing done to it
    if (g_settings.eye_test == 1 || g_settings.eye_test == 2) corr[1] = corr[0];
    if (g_settings.eye_test == 3) corr[0] = corr[1];
    if (g_settings.eye_test == 4) corr[0] = corr[1] = Mat4::identity();
    glx::set_fade(his_eyes && g_settings.body_fade, window_depth(cam, 0.17f), window_depth(cam, 0.33f));
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Placing the screens

void recentre(const Pose& head) {
    g_anchor_serial++;
    g_anchor_pos = head.position;
    g_anchor_yaw = quest::tracking_yaw(head.orientation);
    g_hud_yaw = g_anchor_yaw;
    g_hud_pitch = 0;
    g_anchored = true;
    g_cutscene_placed = false;
    g_cine_origin_set = false;  // 0.6.2: a cutscene around him counts again from here
    LOGI("vr: recentred");
}

Pose screen_pose() {
    const Quat q = quest::yaw_quat(g_anchor_yaw);
    return Pose{g_anchor_pos + quest::rotate(q, Vec3{0, -0.05f, -g_settings.screen_distance}), q};
}

// The cutscene's screen: the big screen's distance, level, before the head as it was when the cutscene began.
Pose cutscene_pose(const Pose& head) {
    if (!g_cutscene_placed) {
        const Quat q = quest::yaw_quat(quest::tracking_yaw(head.orientation));
        g_cutscene_pose = Pose{head.position + quest::rotate(q, Vec3{0, 0, -g_settings.screen_distance}), q};
        g_cutscene_placed = true;
    }
    return g_cutscene_pose;
}

Pose hud_pose(const Pose& head, double dt, bool fight) {
    // The HUD follows the head lazily: still for small looks, along when the head turns away, left and right and (0.4.0)
    // up and down too (looking up a building or down from a roof no longer leaves it behind; never more than 35 degrees
    // up or 45 down, where a neck stays). In a fight it keeps closer and quicker (the counter's flash and the QTE
    // prompts follow the turn to face an enemy).
    const float yaw_dead = fight ? 0.20f : 0.35f, pitch_dead = fight ? 0.18f : 0.30f;
    const float speed = static_cast<float>(dt) * (fight ? 5.0f : 3.0f);
    const float target = quest::tracking_yaw(head.orientation);
    const float diff = quest::wrap_angle(target - g_hud_yaw);
    if (std::fabs(diff) > yaw_dead) {
        g_hud_yaw = quest::wrap_angle(g_hud_yaw + std::copysign(std::min(std::fabs(diff) - yaw_dead, speed), diff));
    }
    const Vec3 fwd = quest::rotate(head.orientation, Vec3{0, 0, -1});
    const float look_pitch = std::asin(std::clamp(fwd.y, -1.0f, 1.0f));
    const float pd = look_pitch - g_hud_pitch;
    if (std::fabs(pd) > pitch_dead) {
        g_hud_pitch += std::copysign(std::min(std::fabs(pd) - pitch_dead, speed), pd);
    }
    g_hud_pitch = std::clamp(g_hud_pitch, -0.78f, 0.61f);
    // yaw, then the pitch about the sheet's own x axis: it stays square to the eyes
    const Quat q = quest::yaw_quat(g_hud_yaw) *
                   Quat{std::sin(g_hud_pitch * 0.5f), 0, 0, std::cos(g_hud_pitch * 0.5f)};
    return Pose{head.position + quest::rotate(q, Vec3{0, -0.10f, -g_settings.hud_distance}), q};
}

// The phone: over the holding hand, its face to the eyes, turned with the wrist.
Pose phone_pose(const quest::FrameInfo& fi, int hand) {
    const Pose& g = fi.hand_grip[hand];
    const Vec3 up_g = quest::rotate(g.orientation, Vec3{0, 1, 0});
    const Vec3 fwd_g = quest::rotate(g.orientation, Vec3{0, 0, -1});
    const Vec3 pos = g.position + up_g * 0.085f + fwd_g * 0.02f;
    const Vec3 z = normalize(fi.head.position - pos);
    Vec3 xr = quest::rotate(g.orientation, Vec3{1, 0, 0});
    xr = normalize(xr - z * dot(xr, z));
    if (quest::length(xr) < 0.5f) xr = normalize(cross(Vec3{0, 1, 0}, z));
    // the wrist's roll, but never past a quarter turn from level (a phone read sideways is no use)
    const Vec3 level = normalize(cross(Vec3{0, 1, 0}, z));
    if (quest::length(level) > 0.5f && dot(xr, level) < 0.3f) {
        xr = normalize(level * 0.7f + xr * 0.3f);
    }
    const Vec3 ya = cross(z, xr);
    return Pose{pos, quat_from_axes(xr, ya, z)};
}

// ---------------------------------------------------------------------------------------------------------------
// The pointer

struct PointerHit {
    bool hit = false;
    Vec3 origin, dir, point;
    float distance = 0;
    float u = 0, v = 0;
};

PointerHit point_at(const quest::FrameInfo& fi, int hand, const Pose& screen, float width, float height) {
    PointerHit out;
    if (!fi.hand_valid[hand]) {
        return out;
    }
    const Pose& aim = fi.hand_aim[hand];
    out.origin = aim.position;
    out.dir = normalize(quest::rotate(aim.orientation, Vec3{0, 0, -1}));
    const Vec3 n = quest::rotate(screen.orientation, Vec3{0, 0, 1});
    const float denom = dot(out.dir, n);
    if (denom > -1e-4f) {
        return out;
    }
    const float t = dot(screen.position - out.origin, n) / denom;
    if (t <= 0 || t > 20.0f) {
        return out;
    }
    out.point = out.origin + out.dir * t;
    const Vec3 local = quest::rotate(quest::conjugate(screen.orientation), out.point - screen.position);
    out.u = local.x / width + 0.5f;
    out.v = 0.5f - local.y / height;
    out.distance = t;
    out.hit = out.u >= 0 && out.u <= 1 && out.v >= 0 && out.v <= 1;
    return out;
}

void touch_at(JNIEnv* env, bool down, float u, float v, int hand) {
    if (!game_ready()) return;  // (a trigger still held from the launcher's Play: not a tap on the game)
    const int gw = glx::game_width(), gh = glx::game_height();
    const int x = static_cast<int>(std::clamp(u, 0.0f, 1.0f) * static_cast<float>(gw - 1));
    const int y = static_cast<int>(std::clamp(v, 0.0f, 1.0f) * static_cast<float>(gh - 1));
    if (down && !g_touch_down) {
        touch(env, 1, x, y);
        g_touch_down = true;
        g_touch_x = x;
        g_touch_y = y;
        haptic(hand, 0.3f, 0.02f, kFeelMenu);
    } else if (down && g_touch_down && (x != g_touch_x || y != g_touch_y)) {
        touch(env, 2, x, y);
        g_touch_x = x;
        g_touch_y = y;
    } else if (!down && g_touch_down) {
        touch_release(env);
    }
}

// The pointer over a screen: the hand's trigger is a finger on the game's touchscreen.
bool pointer(JNIEnv* env, const quest::FrameInfo& fi, const Pose& screen, float width, float height,
             quest::PointerLayers& layers) {
    const quest::Controls& c = fi.controls;
    const float trig[2] = {c.left_trigger, c.right_trigger};
    for (int h = 0; h < 2; h++) {
        const bool was = g_trigger_down[h];
        g_trigger_down[h] = was ? trig[h] > 0.35f : trig[h] > 0.55f;
        if (g_pointer_lock < 0 && g_trigger_down[h] && !was && h != g_pointer_hand && !g_touch_down) {
            g_pointer_hand = h;  // the hand that pulls its trigger points
        }
    }
    const int hand = g_pointer_lock >= 0 ? g_pointer_lock : g_pointer_hand;
    const PointerHit hit = point_at(fi, hand, screen, width, height);
    if (hit.hit != g_on_screen) {
        g_on_screen = hit.hit;
        if (hit.hit) haptic(hand, 0.12f, 0.012f, kFeelMenu);
    }
    const bool down = g_trigger_down[hand];
    touch_at(env, down && (hit.hit || g_touch_down), hit.u, hit.v, hand);
    if (fi.hand_valid[hand]) {
        const float len = hit.hit ? hit.distance : 1.5f;
        const Vec3 center = hit.origin + hit.dir * (len * 0.5f);
        const Vec3 xa = hit.dir;
        const Vec3 to_head = normalize(fi.head.position - center);
        Vec3 za = normalize(to_head - xa * dot(to_head, xa));
        if (quest::length(za) < 0.5f) za = normalize(cross(xa, Vec3{0, 1, 0}));
        const Vec3 ya = cross(za, xa);
        layers.beam = true;
        layers.beam_pose = Pose{center, quat_from_axes(xa, ya, za)};
        layers.beam_length = len;
        if (hit.hit) {
            layers.dot = true;
            const Vec3 n = quest::rotate(screen.orientation, Vec3{0, 0, 1});
            layers.dot_pose = Pose{hit.point + n * 0.004f, screen.orientation};
            layers.dot_scale = down ? 0.8f : 1.0f;
        }
        layers.look = 1;
    }
    return down;
}

// The phone's screen poked with the other hand's first finger: a touch while the fingertip is on the glass. True while
// the finger is near enough to own the screen (the pointer then waits).
bool poke(JNIEnv* env, const quest::FrameInfo& fi, int hand, const Pose& phone, float width, float height,
          quest::PointerLayers& layers) {
    if (!fi.hand_valid[hand]) return false;
    const float curl = hand == 0 ? fi.controls.left_trigger : fi.controls.right_trigger;
    const float hand_size = std::clamp(100.0f / std::max(1e-3f, g_settings.world_scale), 0.5f, 2.0f);  // overlay's m_size
    const Vec3 tip = index_tip(fi.hand_grip[hand], hand == 0, curl, hand_size);
    const Vec3 local = quest::rotate(quest::conjugate(phone.orientation), tip - phone.position);
    const float u = local.x / width + 0.5f, v = 0.5f - local.y / height;
    const bool over = u > -0.05f && u < 1.05f && v > -0.05f && v < 1.05f;
    const bool near = over && local.z < 0.05f && local.z > -0.06f;
    const bool on = over && (g_poke_down ? local.z < kPhoneTouchOff : local.z < kPhoneTouchOn);
    if (on != g_poke_down) {
        g_poke_down = on;
        if (on) haptic(hand, 0.35f, 0.02f, kFeelMenu);
    }
    if (near || g_poke_down) touch_at(env, on, u, v, hand);
    if (near) {
        const Vec3 n = quest::rotate(phone.orientation, Vec3{0, 0, 1});
        const Vec3 on_glass = tip - n * local.z;
        layers.dot = true;
        layers.dot_pose = Pose{on_glass + n * 0.003f, phone.orientation};
        layers.dot_scale = on ? 0.35f : 0.5f;
        layers.look = 1;
    }
    return near || g_poke_down;
}

// ---------------------------------------------------------------------------------------------------------------
// The VR options in the headset (InGameOptions.java: the launcher's pages and keys, saved as the launcher saves them).
// Menu held 1 s opens and closes them; a tap of Menu is the game's Start, sent as it is let go. While they are open
// the game gets no input (it keeps running: a tap of Menu first pauses it).

constexpr int kNavUp = 1, kNavDown = 2, kNavLeft = 4, kNavRight = 8, kNavActivate = 16, kNavBack = 32,
              kNavPagePrev = 64, kNavPageNext = 128;
constexpr int kOptRedraw = 1, kOptChanged = 2, kOptClose = 4, kOptClick = 8;
constexpr float kOptionsWidth = 1.15f;  // metres

bool g_opts_broken = false;
bool g_opts_shown = false;
Pose g_opts_pose;
std::vector<std::uint8_t> g_opts_java;  // Java's picture (top row first), its direct buffer's memory
std::vector<std::uint8_t> g_opts_gl;    // the same, first row the bottom (GL's)
jobject g_opts_buffer = nullptr;
long long g_opts_serial = 0;
bool g_opts_trigger[2] = {false, false};
int g_opts_hand = 1;
int g_opts_nav_held = 0;
double g_opts_nav_next = 0;
bool g_opts_prev_a = false, g_opts_prev_b = false, g_opts_prev_grip[2] = {false, false};
bool g_opts_on_panel = false;
// the Menu button: down since, held long enough for the options, the game's Start until
bool g_menu_button = false;
double g_menu_button_since = 0;
bool g_menu_button_long = false;
double g_start_until = 0;
std::vector<std::uint8_t> g_note_java, g_note_gl;
jobject g_note_buffer = nullptr;
bool g_note_broken = false;

bool java_ok(JNIEnv* env, const char* what, bool& broken) {
    if (!env->ExceptionCheck()) return true;
    env->ExceptionDescribe();
    env->ExceptionClear();
    broken = true;
    LOGE("vr: %s failed in Java: off for this run", what);
    return false;
}

// 0.6.4 one of the port's own sounds (SfxSynth.java: "tap", "phone_out", "phone_away", "spidey_sense", ...), made in code.
bool port_sound(JNIEnv* env, const char* name, float gain) {
    static bool s_broken = false;
    if (s_broken || g_sound_cls == nullptr || g_sound_play == nullptr || env == nullptr) return false;
    jstring n = env->NewStringUTF(name);
    if (n == nullptr) {
        env->ExceptionClear();
        return false;
    }
    env->CallStaticVoidMethod(g_sound_cls, g_sound_play, n, static_cast<jfloat>(gain));
    env->DeleteLocalRef(n);
    return java_ok(env, "a sound of the port's", s_broken);
}

jobject direct_buffer(JNIEnv* env, std::vector<std::uint8_t>& memory, size_t size) {
    memory.assign(size, 0);
    jobject local = env->NewDirectByteBuffer(memory.data(), static_cast<jlong>(size));
    if (local == nullptr) {
        env->ExceptionClear();
        return nullptr;
    }
    jobject global = env->NewGlobalRef(local);
    env->DeleteLocalRef(local);
    return global;
}

void flip_rows(const std::vector<std::uint8_t>& from, std::vector<std::uint8_t>& to, int width, int height) {
    const size_t row = static_cast<size_t>(width) * 4;
    to.resize(row * static_cast<size_t>(height));
    for (int y = 0; y < height; y++) {
        std::memcpy(to.data() + static_cast<size_t>(height - 1 - y) * row, from.data() + static_cast<size_t>(y) * row, row);
    }
}

// The note's words as a picture (VrMenu::set_card): null where Java cannot draw it (the headset's letters then).
const std::uint8_t* note_card(void* ctx, const char* text) {
    auto* env = static_cast<JNIEnv*>(ctx);
    if (env == nullptr || g_note_broken || g_opts == nullptr || g_opts_note == nullptr || text == nullptr) return nullptr;
    crash::Phase phase("vr: a note's picture (InGameOptions.renderNote)");
    if (g_note_buffer == nullptr) {
        g_note_buffer = direct_buffer(env, g_note_java, static_cast<size_t>(quest::kCardWidth) * quest::kCardHeight * 4);
        if (g_note_buffer == nullptr) {
            g_note_broken = true;
            LOGW("vr: no buffer for the notes' pictures: the headset's letters instead");
            return nullptr;
        }
    }
    jstring words = env->NewStringUTF(text);
    if (words == nullptr) {
        env->ExceptionClear();
        return nullptr;
    }
    const jboolean ok = env->CallStaticBooleanMethod(g_opts, g_opts_note, words, g_note_buffer);
    env->DeleteLocalRef(words);
    if (!java_ok(env, "a note's picture", g_note_broken) || !ok) return nullptr;
    flip_rows(g_note_java, g_note_gl, quest::kCardWidth, quest::kCardHeight);
    return g_note_gl.data();
}

// After a change in the headset: the options read again. What the game's start set up (its screen, the headset's rate,
// CPU and GPU levels and sharpening, the game's own profile values) stays as it is until the next start; foveation,
// the shared shadows and (0.6.2, the owner) the view itself apply at once: first or third person, 3D or the big screen.
void reload_settings() {
    const Settings keep = g_settings;
    settings_load();
    g_settings.render_height = keep.render_height;
    g_settings.refresh = keep.refresh;
    g_settings.boost = keep.boost;
    g_settings.cpu_level = keep.cpu_level;
    g_settings.gpu_level = keep.gpu_level;
    g_settings.sharpen = keep.sharpen;
    g_settings.shadows = keep.shadows;
    g_settings.people_shadows = keep.people_shadows;
    g_settings.detail_distance = keep.detail_distance;
    g_settings.view_distance = keep.view_distance;
    g_settings.game_fov = keep.game_fov;
    g_settings.crowds = keep.crowds;
    g_settings.effects = keep.effects;
    configure_motion();
    g_view_choice = g_settings.view == 1 ? 2 : 0;  // 0.6.2: the view chosen, now (no restart)
    g_big_screen = g_view_choice == 2;
    if (keep.camera != g_settings.camera || keep.view != g_settings.view) {
        g_fp_told_lost = false;
        LOGI("vr: the view changed in the VR menu, at once: %s", g_big_screen ? "the big screen"
                                                                : g_settings.camera == 1 ? "first person" : "third person");
    }
    LOGI("vr: options changed in the headset: camera %s, world scale %.0f, touch %d, haptics %d (x%.2f), turn %s, "
         "hints %d",
         g_settings.camera == 1 ? "first person" : "third person", g_settings.world_scale,
         g_settings.hand_touch ? 1 : 0, g_settings.haptics ? 1 : 0,
         g_settings.haptic_strength, g_settings.turn == 1 ? "snap" : "smooth", g_settings.hints ? 1 : 0);
}

// The VR options changed: the phone's music volume and size with them.
void phone_options(JNIEnv* env) {
    static bool s_broken = false;
    if (s_broken || g_phone_cls == nullptr || g_ph_options == nullptr) return;
    env->CallStaticVoidMethod(g_phone_cls, g_ph_options);
    java_ok(env, "the phone's settings", s_broken);
}

void options_close(JNIEnv* env) {
    if (!g_opts_shown) return;
    g_opts_shown = false;
    g_opts_on_panel = false;
    if (!g_opts_broken) {
        env->CallStaticVoidMethod(g_opts, g_opts_close);
        java_ok(env, "closing the VR options", g_opts_broken);
    }
    if (g_headset != nullptr) g_headset->show_menu(quest::MenuLayer{});
    LOGI("vr: the VR options closed");
}

bool options_open(JNIEnv* env, const quest::FrameInfo& fi) {
    if (g_opts_broken || g_opts == nullptr || g_opts_open == nullptr || g_opts_input == nullptr ||
        g_opts_render == nullptr || g_opts_close == nullptr) {
        return false;
    }
    crash::Phase phase("vr: opening the VR options (InGameOptions.java)");
    const jboolean ok = env->CallStaticBooleanMethod(g_opts, g_opts_open);
    if (!java_ok(env, "opening the VR options", g_opts_broken) || !ok) return false;
    if (g_opts_buffer == nullptr) {
        g_opts_buffer = direct_buffer(env, g_opts_java, static_cast<size_t>(quest::kMenuWidth) * quest::kMenuHeight * 4);
        if (g_opts_buffer == nullptr) {
            g_opts_broken = true;
            LOGE("vr: no buffer for the VR options' picture");
            return false;
        }
    }
    // ahead of the eyes, level, facing them, held still in the room while open
    const Quat q = quest::yaw_quat(quest::tracking_yaw(fi.head.orientation));
    g_opts_pose = Pose{fi.head.position + quest::rotate(q, Vec3{0, -0.06f, -1.3f}), q};
    g_opts_shown = true;
    g_opts_trigger[0] = g_opts_trigger[1] = true;  // (a trigger held now is not a click)
    g_opts_nav_held = -1;
    const quest::Controls& c = fi.controls;
    g_opts_prev_a = c.a || c.x;
    g_opts_prev_b = c.b || c.y;
    g_opts_prev_grip[0] = c.left_grip > 0.7f;
    g_opts_prev_grip[1] = c.right_grip > 0.7f;
    release_all(env);
    g_poke_down = false;
    LOGI("vr: the VR options opened");
    return true;
}

// A frame with the options open: the pointer and the sticks to them, their picture to the headset.
void options_frame(JNIEnv* env, const quest::FrameInfo& fi, double now, quest::PointerLayers& layers) {
    crash::Phase phase("vr: the VR options (InGameOptions.java)");
    const float w = kOptionsWidth;
    const float h = w * static_cast<float>(quest::kMenuHeight) / static_cast<float>(quest::kMenuWidth);
    const quest::Controls& c = fi.controls;
    // the pointer: the hand that pulled its trigger last (or the one that points at the options)
    const float trig[2] = {c.left_trigger, c.right_trigger};
    for (int hd = 0; hd < 2; hd++) {
        const bool was = g_opts_trigger[hd];
        g_opts_trigger[hd] = was ? trig[hd] > 0.35f : trig[hd] > 0.55f;
        if (g_opts_trigger[hd] && !was) g_opts_hand = hd;
    }
    PointerHit hit = point_at(fi, g_opts_hand, g_opts_pose, w, h);
    if (!hit.hit && !g_opts_trigger[g_opts_hand]) {
        const PointerHit other = point_at(fi, 1 - g_opts_hand, g_opts_pose, w, h);
        if (other.hit) {
            g_opts_hand = 1 - g_opts_hand;
            hit = other;
        }
    }
    const bool press = g_opts_trigger[g_opts_hand];
    if (hit.hit != g_opts_on_panel) {
        g_opts_on_panel = hit.hit;
        if (hit.hit) haptic(g_opts_hand, 0.12f, 0.012f, kFeelMenu);
    }
    if (fi.hand_valid[g_opts_hand]) {
        const float len = hit.hit ? hit.distance : 1.5f;
        const Vec3 center = hit.origin + hit.dir * (len * 0.5f);
        const Vec3 xa = hit.dir;
        const Vec3 to_head = normalize(fi.head.position - center);
        Vec3 za = normalize(to_head - xa * dot(to_head, xa));
        if (quest::length(za) < 0.5f) za = normalize(cross(xa, Vec3{0, 1, 0}));
        const Vec3 ya = cross(za, xa);
        layers.beam = true;
        layers.beam_pose = Pose{center, quat_from_axes(xa, ya, za)};
        layers.beam_length = len;
        if (hit.hit) {
            layers.dot = true;
            const Vec3 n = quest::rotate(g_opts_pose.orientation, Vec3{0, 0, 1});
            layers.dot_pose = Pose{hit.point + n * 0.004f, g_opts_pose.orientation};
            layers.dot_scale = press ? 0.8f : 1.0f;
        }
        layers.look = 1;
    }
    // the sticks (either), held: again after 0.45 s, then every 0.12 s; A or X changes, B or Y closes, the grips turn
    // the pages
    int nav = 0;
    const float sx = std::fabs(c.left_x) > std::fabs(c.right_x) ? c.left_x : c.right_x;
    const float sy = std::fabs(c.left_y) > std::fabs(c.right_y) ? c.left_y : c.right_y;
    int dir = 0;
    const float on = g_opts_nav_held > 0 ? 0.4f : 0.6f;
    if (std::fabs(sy) >= std::fabs(sx)) {
        if (sy > on) dir = kNavUp;
        else if (sy < -on) dir = kNavDown;
    } else {
        if (sx > on) dir = kNavRight;
        else if (sx < -on) dir = kNavLeft;
    }
    if (g_opts_nav_held < 0) {
        if (dir == 0) g_opts_nav_held = 0;  // (a stick held as they opened: nothing until it is let go)
    } else if (dir != g_opts_nav_held) {
        g_opts_nav_held = dir;
        if (dir != 0) {
            nav |= dir;
            g_opts_nav_next = now + 0.45;
        }
    } else if (dir != 0 && now >= g_opts_nav_next) {
        nav |= dir;
        g_opts_nav_next = now + 0.12;
    }
    const bool a = c.a || c.x, b = c.b || c.y;
    if (a && !g_opts_prev_a) nav |= kNavActivate;
    if (b && !g_opts_prev_b) nav |= kNavBack;
    g_opts_prev_a = a;
    g_opts_prev_b = b;
    for (int hd = 0; hd < 2; hd++) {
        const float grip = hd == 0 ? c.left_grip : c.right_grip;
        const bool down = g_opts_prev_grip[hd] ? grip > 0.5f : grip > 0.7f;
        if (down && !g_opts_prev_grip[hd]) nav |= hd == 0 ? kNavPagePrev : kNavPageNext;
        g_opts_prev_grip[hd] = down;
    }
    const jint r = env->CallStaticIntMethod(g_opts, g_opts_input, static_cast<jfloat>(hit.u), static_cast<jfloat>(hit.v),
                                            static_cast<jboolean>(hit.hit), static_cast<jboolean>(press),
                                            static_cast<jint>(nav));
    if (!java_ok(env, "the VR options' input", g_opts_broken)) {
        options_close(env);
        return;
    }
    if ((r & kOptClick) != 0) haptic(nav != 0 ? 1 : g_opts_hand, 0.18f, 0.012f, kFeelMenu);
    if ((r & kOptChanged) != 0) {
        reload_settings();
        phone_options(env);
    }
    if ((r & kOptClose) != 0) {
        options_close(env);
        return;
    }
    if ((r & kOptRedraw) != 0 || g_opts_gl.empty()) {
        const jboolean drawn = env->CallStaticBooleanMethod(g_opts, g_opts_render, g_opts_buffer);
        if (!java_ok(env, "drawing the VR options", g_opts_broken)) {
            options_close(env);
            return;
        }
        if (drawn) {
            flip_rows(g_opts_java, g_opts_gl, quest::kMenuWidth, quest::kMenuHeight);
            g_opts_serial++;
        }
    }
    if (g_opts_gl.empty()) return;
    quest::MenuLayer m;
    m.shown = true;
    m.pose = g_opts_pose;
    m.width = w;
    m.height = h;
    m.pixels = g_opts_gl.data();
    m.serial = g_opts_serial;
    g_headset->show_menu(m);
}

// The Menu button, each frame before the controllers go to the game: held 1 s the options (open or closed), a tap the
// game's Start (0.1 s of it once let go), or with the options open their closing. fi.controls.menu is then the game's.
// ---------------------------------------------------------------------------------------------------------------
// 0.6.2 (the owner): menus. Every menu that comes up in play comes BEFORE him: level, where he looks as it opens,
// gliding in over a quarter second, the world as it was dimmed behind it; still in the room while open (it follows
// only when he turns more than 50 degrees from it). The one menu in a hand is the PHONE, and only when he takes it: the
// grip pressed with a controller behind his hip (behind his back's plane, below the waist, near either hip; his
// body's yaw from the chest) takes it out. The game's own menu (its phone) opens in that hand, the hand round it; the
// other hand's finger taps it, the holding hand's stick scrolls it (a finger drawn across its glass), the grip let go
// puts it away and closes the game's menu (Start, then B while it stays). (The wrist keeps only the map, its option.)

bool g_menu_placed = false;
double g_menu_since = 0;
float g_menu_yaw = 0;
Vec3 g_menu_head;
long g_menus_placed = 0;

Pose menu_pose(const Pose& head, double now, double dt) {
    const float look = quest::tracking_yaw(head.orientation);
    if (!g_menu_placed) {
        g_menu_placed = true;
        g_menu_since = now;
        g_menu_yaw = look;
        g_menu_head = head.position;
        if (++g_menus_placed <= 50) LOGI("vr: a menu in play: before him, where he looks (%.0f deg)", look * 57.2958f);
    }
    const float off = quest::wrap_angle(look - g_menu_yaw);
    constexpr float kFollowPast = 0.87f;  // 50 degrees
    if (std::fabs(off) > kFollowPast) {
        const float step = std::min(std::fabs(off) - kFollowPast, static_cast<float>(dt) * 3.0f);
        g_menu_yaw = quest::wrap_angle(g_menu_yaw + std::copysign(step, off));
    }
    const float t = std::clamp(static_cast<float>((now - g_menu_since) / 0.25), 0.0f, 1.0f);
    const float s = t * t * (3.0f - 2.0f * t);
    const Quat q = quest::yaw_quat(g_menu_yaw);
    const float d = g_settings.screen_distance * (1.12f - 0.12f * s);
    return Pose{g_menu_head + quest::rotate(q, Vec3{0, -0.05f - 0.10f * (1.0f - s), -d}), q};
}

// 0.6.4 (the owner: "it doesn't pull out an actual phone", "basically identical to our SM2 phone"): the grip behind the hip
// takes out a real phone (vr/phone.h), rigid in his hand while he plays on. LOCKED: the lock screen, until it is raised
// and looked at for a quarter second, or tapped. UI: the port's phone screen (PhoneUi.java: Home and its apps), the other
// hand's finger (or its pointer and trigger) on the glass, the holding hand's stick, A/X or trigger, and B/Y. GAME: the
// game's own menu on the same glass (its world not drawn meanwhile: the last picture of it behind, turned to the eyes).
// Away: the grip let go, back behind the hip, B on Home, a fight, or play stopping. While it is out the game gets
// nothing of the holding hand and no trigger or button of the other; once away, nothing pressed counts until let go.
enum PhoneState : int { kPhoneAway = 0, kPhoneLocked = 1, kPhoneUi = 2, kPhoneGame = 3 };
int g_phone_state = kPhoneAway;
bool g_phone_held = false;     // (out: any state but away)
int g_phone_hand = 0;
double g_phone_look_since = -1, g_phone_off_hip_since = -1, g_phone_no_play_since = -1;
bool g_phone_off_hip = false;  // the hand has left the hip since it took the phone: back there puts it away
bool g_phone_linger = false, g_phone_linger_fists = true;
bool g_phone_finger = false, g_phone_ptr = false, g_phone_ptr_was = true;
bool g_phone_prev_a = true, g_phone_prev_b = true, g_phone_prev_trig = true;
bool g_phone_camera = false, g_phone_redraw = false, g_phone_upload = false;
double g_phone_drawn_at = -10;
StickNav g_phone_nav;
std::vector<std::uint8_t> g_phone_java;  // its screen (Java's picture, the top row first), the direct buffer's memory
jobject g_phone_buffer = nullptr;
bool g_phone_broken = false;
long g_phone_woke_look = 0, g_phone_woke_tap = 0, g_phone_woke_menu = 0, g_phone_games = 0, g_phone_touches = 0;
long g_phone_away_grip = 0, g_phone_away_hip = 0, g_phone_away_b = 0, g_phone_away_fight = 0, g_phone_away_other = 0;
long g_phone_live_frames = 0, g_phone_menu_frames = 0, g_phone_flat_frames = 0;
constexpr int kPhonePicW = 1280, kPhonePicH = 720;  // PhoneUi.WIDTH, HEIGHT
constexpr int kPhRedraw = 1, kPhClick = 2, kPhClose = 4, kPhGame = 8, kPhVrMenu = 16, kPhSettings = 32, kPhCamera = 64,
              kPhShutter = 128;

// The phone as the option makes it, its picture the game's shape.
PhoneSpec phone_spec_now() {
    const int gw = glx::game_width(), gh = glx::game_height();
    return phone_spec(g_settings.phone_width, gw > 0 && gh > 0 ? static_cast<float>(gw) / static_cast<float>(gh)
                                                                : 16.0f / 9.0f);
}
// The phone's own screen works (its Java found and not failed, its drawing not failed): else the 0.6.3 way, the game's
// menu flat in the hand.
bool phone_screen_works() {
    return !g_phone_broken && g_phone_cls != nullptr && g_ph_open != nullptr && g_ph_wake != nullptr &&
           g_ph_close != nullptr && g_ph_game_closed != nullptr && g_ph_input != nullptr && g_ph_render != nullptr &&
           g_phone_gl.usable();
}
void phone_call(JNIEnv* env, jmethodID m, const char* what) {
    if (g_phone_broken || g_phone_cls == nullptr || m == nullptr) return;
    env->CallStaticVoidMethod(g_phone_cls, m);
    java_ok(env, what, g_phone_broken);
}
void phone_game_closed(JNIEnv* env, bool opened) {
    if (g_phone_broken || g_phone_cls == nullptr || g_ph_game_closed == nullptr) return;
    env->CallStaticVoidMethod(g_phone_cls, g_ph_game_closed, static_cast<jboolean>(opened));
    java_ok(env, "the phone's Home", g_phone_broken);
}
bool g_phone_grip[2] = {false, false};
bool g_phone_seen_menus = false;
double g_phone_since = 0;
double g_phone_game_at = 0;    // the game's menu asked for on its glass
int g_phone_close_tries = -1;  // putting it away: -1 nothing to close; 0 Start next; 1, 2 B next
double g_phone_close_at = 0;
double g_b_until = 0;          // the game's B pressed until (closing its menu)
long g_phone_grabs = 0, g_phone_grips_elsewhere = 0;
bool g_phone_drag = false;
int g_phone_drag_axis = 1;
float g_phone_drag_dir = 1, g_phone_drag_u = 0.5f, g_phone_drag_v = 0.5f, g_phone_drag_moved = 0;

// The controller behind his hip: behind the back's plane, below the waist, within reach of either hip.
bool behind_hip(const quest::FrameInfo& fi, int h) {
    if (!fi.hand_valid[h] || !fi.views_valid) return false;
    const float yaw = g_chest_valid && g_first_person ? g_chest.yaw : quest::tracking_yaw(fi.head.orientation);
    const Vec3 f{-std::sin(yaw), 0, -std::cos(yaw)}, r{std::cos(yaw), 0, -std::sin(yaw)};
    const Vec3 d = fi.hand_grip[h].position - fi.head.position;
    const float back = -(d.x * f.x + d.z * f.z), side = d.x * r.x + d.z * r.z, down = -d.y;
    return back > 0.05f && down > 0.40f && down < 1.20f && std::fabs(side) < 0.45f;
}

void phone_away(JNIEnv* env, double now, const char* why, long& count, bool fight = false) {
    if (!g_phone_held) return;
    const bool game = g_phone_state == kPhoneGame;
    g_phone_held = false;
    g_phone_state = kPhoneAway;
    g_phone_camera = false;
    g_phone_linger = true;
    g_phone_linger_fists = !fight;  // (a fist closed as a fight starts is a fist at once)
    count++;
    if (game) {
        g_phone_close_tries = 0;
        g_phone_close_at = now + (g_phone_seen_menus ? 0.0 : 0.35);
    }
    phone_call(env, g_ph_close, "putting the phone away");
    port_sound(env, "phone_away", 0.6f);
    haptic(g_phone_hand, 0.3f, 0.03f, kFeelMenu);
    LOGI("vr: the phone put away (%s, %.1f s out)%s", why, now - g_phone_since, game ? ": the game's menu closes" : "");
}

// The other hand's first fingertip, and what it does on the phone's glass.
PhoneTouch phone_finger(const quest::FrameInfo& fi, const PhoneSpec& spec, const Pose& glass, bool was, Vec3& tip) {
    const int o = 1 - g_phone_hand;
    if (!fi.hand_valid[o] || !fi.hand_valid[g_phone_hand]) return PhoneTouch{};
    const float curl = o == 0 ? fi.controls.left_trigger : fi.controls.right_trigger;
    const float size = std::clamp(100.0f / std::max(1e-3f, g_settings.world_scale), 0.5f, 2.0f);
    tip = index_tip(fi.hand_grip[o], o == 0, curl, size);
    return phone_touch(glass, spec, tip, was);
}

void phone_game_open(double now) {
    g_phone_state = kPhoneGame;
    g_phone_seen_menus = false;
    g_phone_game_at = now;
    g_phone_games++;
    g_phone_camera = false;
    g_start_until = now + 0.1;  // the game's own menu, as a tap of Menu opens it
}

void phone_frame(JNIEnv* env, const quest::FrameInfo& fi, bool three_d, bool menus, double now) {
    const quest::Controls& c = fi.controls;
    for (int h = 0; h < 2; h++) {
        const float grip = h == 0 ? c.left_grip : c.right_grip;
        const bool down = g_phone_grip[h] ? grip > 0.35f : grip > 0.7f;
        const bool edge = down && !g_phone_grip[h];
        g_phone_grip[h] = down;
        if (!edge || g_phone_held || !g_settings.phone_menus || !three_d || menus || g_opts_shown || !g_played) continue;
        if (in_combat(now) || player_fighting() || !behind_hip(fi, h)) {  // (0.6.3: a fist in a fight is a fist)
            g_phone_grips_elsewhere++;
            continue;
        }
        g_phone_held = true;
        g_phone_hand = h;
        g_phone_since = now;
        g_phone_seen_menus = false;
        g_phone_close_tries = -1;
        g_phone_drag = false;
        g_phone_look_since = g_phone_off_hip_since = g_phone_no_play_since = -1;
        g_phone_off_hip = false;
        g_phone_finger = g_phone_ptr = false;
        g_phone_ptr_was = g_phone_prev_a = g_phone_prev_b = g_phone_prev_trig = true;  // (what is down now is no press)
        g_phone_camera = false;
        g_phone_redraw = true;
        g_phone_drawn_at = -10;
        g_phone_nav.reset();
        g_phone_linger = false;
        g_phone_grabs++;
        haptic(h, 0.5f, 0.05f, kFeelMenu);
        bool screen = phone_screen_works();
        if (screen && g_phone_buffer == nullptr) {
            g_phone_buffer = direct_buffer(env, g_phone_java, static_cast<size_t>(kPhonePicW) * kPhonePicH * 4);
            if (g_phone_buffer == nullptr) {
                g_phone_broken = true;
                screen = false;
                LOGE("vr: no buffer for the phone's screen");
            }
        }
        if (screen) {
            const jboolean ok = env->CallStaticBooleanMethod(g_phone_cls, g_ph_open);
            screen = java_ok(env, "taking out the phone", g_phone_broken) && ok;
        }
        port_sound(env, "phone_out", 0.7f);
        if (screen) {
            g_phone_state = kPhoneLocked;
            LOGI("vr: the phone taken from behind the %s hip: in his hand (raise it and look at it, or tap it)",
                 h == 0 ? "left" : "right");
        } else {
            phone_game_open(now);
            LOGI("vr: the phone taken from behind the %s hip: the game's menu opens in that hand (the phone's own screen "
                 "does not work here)", h == 0 ? "left" : "right");
        }
    }
    if (g_phone_held) {
        const float grip = g_phone_hand == 0 ? c.left_grip : c.right_grip;
        // put back behind the hip: the hand there again after it has been out of it for 0.3 s
        const bool at_hip = behind_hip(fi, g_phone_hand);
        if (!at_hip) {
            if (g_phone_off_hip_since < 0) g_phone_off_hip_since = now;
            if (now - g_phone_off_hip_since > 0.3) g_phone_off_hip = true;
        } else {
            g_phone_off_hip_since = -1;
        }
        if (grip < 0.35f) return phone_away(env, now, "the grip let go", g_phone_away_grip);
        if (g_phone_off_hip && at_hip) return phone_away(env, now, "put back behind the hip", g_phone_away_hip);
        if (g_opts_shown) return phone_away(env, now, "the VR menu opened", g_phone_away_other);
        if (g_phone_state == kPhoneGame) {
            if (menus) g_phone_seen_menus = true;
            if (g_phone_seen_menus && !menus) {  // the game closed its menu: Home again (the flat fallback: away)
                g_phone_state = kPhoneUi;  // (nothing of the game's left to close)
                if (!phone_screen_works()) return phone_away(env, now, "the game closed its menu", g_phone_away_other);
                g_phone_no_play_since = -1;
                g_phone_redraw = true;
                g_phone_nav.reset();
                g_phone_prev_a = g_phone_prev_b = g_phone_prev_trig = g_phone_ptr_was = true;
                phone_game_closed(env, true);
                LOGI("vr: the game closed its menu: the phone's Home");
            } else if (!g_phone_seen_menus && now - g_phone_game_at > 1.5) {
                LOGI("vr: the phone: the game's menu did not open in 1.5 s (a scene that keeps it shut)");
                g_phone_state = kPhoneUi;
                if (!phone_screen_works()) {
                    g_menu.note("The phone cannot come out here.", 2.5, now);
                    return phone_away(env, now, "no menu here", g_phone_away_other);
                }
                g_phone_redraw = true;
                phone_game_closed(env, false);
            }
            return;
        }
        // in his hand while he plays on
        if (menus) {  // the game's menu came up by itself, or Menu was tapped: on the phone's glass
            if (g_phone_state == kPhoneLocked) phone_call(env, g_ph_wake, "waking the phone");
            g_phone_state = kPhoneGame;
            g_phone_seen_menus = true;
            g_phone_game_at = now;
            g_phone_woke_menu++;
            LOGI("vr: the game's menu came up with the phone in his hand: on its glass");
            return;
        }
        if (in_combat(now) || player_fighting()) return phone_away(env, now, "a fight", g_phone_away_fight, true);
        if (!three_d) {
            if (g_phone_no_play_since < 0) g_phone_no_play_since = now;
            if (now - g_phone_no_play_since > 1.0) return phone_away(env, now, "play stopped", g_phone_away_other);
        } else {
            g_phone_no_play_since = -1;
        }
        if (!phone_screen_works()) return phone_away(env, now, "its screen failed", g_phone_away_other);
        if (g_phone_state == kPhoneLocked) {
            const PhoneSpec spec = phone_spec_now();
            const Pose body = phone_hold_pose(fi.hand_grip[g_phone_hand], g_phone_hand == 0, spec);
            const bool looked = fi.views_valid && fi.hand_valid[g_phone_hand] && phone_looked_at(body, fi.head);
            if (!looked) g_phone_look_since = -1;
            else if (g_phone_look_since < 0) g_phone_look_since = now;
            Vec3 tip;
            const bool tapped = phone_finger(fi, spec, phone_glass_pose(body, spec), false, tip).down;
            if (tapped || (looked && now - g_phone_look_since >= 0.25 && now - g_phone_since >= 0.3)) {
                g_phone_state = kPhoneUi;
                g_phone_finger = tapped;  // (that tap woke it: it is no tap on an app)
                g_phone_redraw = true;
                (tapped ? g_phone_woke_tap : g_phone_woke_look)++;
                phone_call(env, g_ph_wake, "waking the phone");
                haptic(g_phone_hand, 0.25f, 0.03f, kFeelMenu);
                LOGI("vr: the phone woke (%s, %.1f s after it came out)", tapped ? "tapped" : "raised and looked at",
                     now - g_phone_since);
            }
        }
        return;
    }
    // putting it away: the game's menu closed again: Start first, then B while it stays (at most twice)
    // (not under the VR menu: the Start would be swallowed there and the B that follows close the VR menu itself)
    if (g_phone_close_tries >= 0 && !g_opts_shown && now >= g_phone_close_at) {
        if (!menus || g_phone_close_tries > 2) {
            if (menus) LOGW("vr: the phone put away, but the game's menu stayed open (B goes back)");
            g_phone_close_tries = -1;
        } else {
            if (g_phone_close_tries == 0) {
                g_start_until = now + 0.1;
            } else {
                g_b_until = now + 0.1;
            }
            g_phone_close_tries++;
            g_phone_close_at = now + 0.6;
        }
    }
}

// The hand that holds the phone: its stick scrolls it, as a finger drawn across its glass from the middle (stick down:
// further down the list; right: the next page). At least an eighth of the glass each time (never a tap).
void phone_stick(JNIEnv* env, const quest::FrameInfo& fi, double dt) {
    const float sx = g_phone_hand == 0 ? fi.controls.left_x : fi.controls.right_x;
    const float sy = g_phone_hand == 0 ? fi.controls.left_y : fi.controls.right_y;
    if (!g_phone_drag) {
        if (std::max(std::fabs(sx), std::fabs(sy)) < 0.5f || g_poke_down || g_touch_down) return;
        g_phone_drag = true;
        g_phone_drag_axis = std::fabs(sx) > std::fabs(sy) ? 0 : 1;
        g_phone_drag_dir = (g_phone_drag_axis == 0 ? sx : sy) > 0 ? 1.0f : -1.0f;
        g_phone_drag_u = g_phone_drag_v = 0.5f;
        g_phone_drag_moved = 0;
        touch_at(env, true, 0.5f, 0.5f, g_phone_hand);
        return;
    }
    const float push = (g_phone_drag_axis == 0 ? sx : sy) * g_phone_drag_dir;
    float step = 0;
    if (push > 0.2f) {
        step = push * 1.1f * static_cast<float>(dt);
    } else if (g_phone_drag_moved < 0.125f) {
        step = 1.1f * static_cast<float>(dt);
    }
    if (step <= 0) {
        touch_at(env, false, g_phone_drag_u, g_phone_drag_v, g_phone_hand);
        g_phone_drag = false;
        return;
    }
    if (g_phone_drag_axis == 0) {
        g_phone_drag_u -= g_phone_drag_dir * step;
    } else {
        g_phone_drag_v += g_phone_drag_dir * step;
    }
    g_phone_drag_moved += step;
    const bool edge = g_phone_drag_u < 0.15f || g_phone_drag_u > 0.85f || g_phone_drag_v < 0.15f || g_phone_drag_v > 0.85f;
    touch_at(env, !edge, g_phone_drag_u, g_phone_drag_v, g_phone_hand);
    if (edge) g_phone_drag = false;  // (again from the middle while the stick stays pushed)
}

// A frame of the phone's own screen (LOCKED or UI): the finger or the pointer on its glass and the holding hand's stick
// and buttons to PhoneUi, its picture to the glass.
void phone_screen_frame(JNIEnv* env, const quest::FrameInfo& fi, const PhoneSpec& spec, const Pose& glass, double now,
                        quest::PointerLayers& layers) {
    crash::Phase phase("vr: the phone's screen (PhoneUi.java)");
    const quest::Controls& c = fi.controls;
    const int o = 1 - g_phone_hand;
    const bool on = g_phone_state == kPhoneUi;
    float u = 0.5f, v = 0.5f;
    bool hover = false, press = false;
    Vec3 tip;
    const PhoneTouch t = phone_finger(fi, spec, glass, g_phone_finger, tip);
    if (t.down && !g_phone_finger && on) {
        haptic(o, 0.35f, 0.02f, kFeelMenu);
        g_phone_touches++;
    }
    g_phone_finger = t.down;
    const Vec3 n = quest::rotate(glass.orientation, Vec3{0, 0, 1});
    const float trig = o == 0 ? c.left_trigger : c.right_trigger;
    const bool trig_down = g_phone_ptr_was ? trig > 0.35f : trig > 0.55f;
    if (t.over || t.down) {
        u = t.u, v = t.v;
        hover = true;
        press = t.down;
        g_phone_ptr = false;
        if (on) {
            layers.dot = true;
            layers.dot_pose = Pose{tip - n * t.depth + n * 0.003f, glass.orientation};
            layers.dot_scale = t.down ? 0.35f : 0.5f;
            layers.look = 1;
        }
    } else if (on) {
        const PointerHit hit = point_at(fi, o, glass, spec.screen_w, spec.screen_h);
        if (trig_down && !g_phone_ptr_was && hit.hit) {
            g_phone_ptr = true;
            haptic(o, 0.25f, 0.015f, kFeelMenu);
        }
        if (!trig_down) g_phone_ptr = false;
        if (hit.hit) u = hit.u, v = hit.v;
        hover = hit.hit;
        press = g_phone_ptr;
        if (hit.hit && hit.distance > 0.02f) {
            const Vec3 center = hit.origin + hit.dir * (hit.distance * 0.5f);
            const Vec3 to_head = normalize(fi.head.position - center);
            Vec3 za = normalize(to_head - hit.dir * dot(to_head, hit.dir));
            if (quest::length(za) < 0.5f) za = normalize(cross(hit.dir, Vec3{0, 1, 0}));
            layers.beam = true;
            layers.beam_pose = Pose{center, quat_from_axes(hit.dir, cross(za, hit.dir), za)};
            layers.beam_length = hit.distance;
            layers.dot = true;
            layers.dot_pose = Pose{hit.point + n * 0.003f, glass.orientation};
            layers.dot_scale = press ? 0.3f : 0.4f;
            layers.look = 1;
        }
    }
    g_phone_ptr_was = trig_down;
    // the holding hand: its stick chooses, its trigger or A/X opens, B/Y goes back (either hand's: the glass says "A" and
    // "B", and the game hears none of them while the phone is out)
    const bool left = g_phone_hand == 0;
    int nav = 0;
    const bool a = c.a || c.x, b = c.b || c.y;
    const bool tr = (left ? c.left_trigger : c.right_trigger) > (g_phone_prev_trig ? 0.35f : 0.6f);
    const bool back = b && !g_phone_prev_b;
    if (on) {
        nav |= g_phone_nav.step(left ? c.left_x : c.right_x, left ? c.left_y : c.right_y, now);
        if ((a && !g_phone_prev_a) || (tr && !g_phone_prev_trig)) nav |= kNavActivate;
        if (back) nav |= kNavBack;
    }
    g_phone_prev_a = a;
    g_phone_prev_b = b;
    g_phone_prev_trig = tr;
    if (!on && back) return phone_away(env, now, "B on the lock screen", g_phone_away_b);
    // what the Status app shows, once a second
    {
        static double s_at = -10;
        static long s_frames = 0;
        if (now - s_at >= 1.0 && g_ph_status != nullptr) {
            const double fps = s_at > 0 && now - s_at < 3.0 ? static_cast<double>(g_frames - s_frames) / (now - s_at) : 0;
            s_at = now;
            s_frames = g_frames;
            float pos[3] = {};
            const bool at = player_position(pos);
            char text[320];
            int len = std::snprintf(text, sizeof text, "view\t%s\ndoing\t%s\nspeed\t%.2f\ngame\tplaying\nplayed\t%.0f\n",
                                    g_first_person ? "First person" : "Third person",
                                    g_body_state == kMoveRunning ? "Running" : g_body_state == kMoveAir ? "In the air"
                                    : g_body_state == kMoveWall ? "On a wall" : g_body_state == kMoveSwinging ? "Swinging"
                                                                                                               : "Standing",
                                    std::sqrt(g_body_hspeed * g_body_hspeed + g_body_vspeed * g_body_vspeed),
                                    g_first_3d_at >= 0 ? now - g_first_3d_at : 0.0);
            if (at && len > 0 && len < static_cast<int>(sizeof text) - 64) {
                len += std::snprintf(text + len, sizeof text - static_cast<size_t>(len), "height\t%.1f\n",
                                     pos[g_up_axis] * g_up_sign / std::max(1.0f, g_settings.world_scale));
            }
            if (fps > 1 && len > 0 && len < static_cast<int>(sizeof text) - 32) {
                std::snprintf(text + len, sizeof text - static_cast<size_t>(len), "fps\t%.0f\n", fps);
            }
            jstring s = env->NewStringUTF(text);
            if (s != nullptr) {
                env->CallStaticVoidMethod(g_phone_cls, g_ph_status, s);
                env->DeleteLocalRef(s);
            }
            if (!java_ok(env, "the phone's status", g_phone_broken)) return;
        }
    }
    const jint r = env->CallStaticIntMethod(g_phone_cls, g_ph_input, static_cast<jfloat>(u), static_cast<jfloat>(v),
                                            static_cast<jboolean>(hover), static_cast<jboolean>(press && on),
                                            static_cast<jint>(nav));
    if (!java_ok(env, "the phone's input", g_phone_broken)) return;
    if ((r & kPhClick) != 0) haptic(nav != 0 ? g_phone_hand : o, 0.18f, 0.012f, kFeelMenu);
    if ((r & kPhShutter) != 0) {
        haptic(g_phone_hand, 0.5f, 0.03f, kFeelMenu);
        haptic(o, 0.3f, 0.02f, kFeelMenu);
    }
    if ((r & kPhSettings) != 0) reload_settings();
    g_phone_camera = on && (r & kPhCamera) != 0;
    g_phone_redraw = g_phone_redraw || (r & kPhRedraw) != 0;
    if ((r & kPhClose) != 0) return phone_away(env, now, "B on its Home", g_phone_away_b);
    if ((r & kPhVrMenu) != 0) {
        phone_away(env, now, "the VR menu chosen on it", g_phone_away_other);
        if (!options_open(env, fi)) {
            g_menu.note("The VR options could not open here: they are in the launcher's Options.", 4.0, now);
        }
        return;
    }
    if ((r & kPhGame) != 0) phone_game_open(now);  // (its "opening" picture below, until the menu comes)
    // its picture: at most about twenty a second (Java draws it in the processor)
    if (g_phone_redraw && now - g_phone_drawn_at >= 0.045) {
        const jboolean drawn = env->CallStaticBooleanMethod(g_phone_cls, g_ph_render, g_phone_buffer);
        if (!java_ok(env, "drawing the phone's screen", g_phone_broken)) return;
        if (drawn) {
            g_phone_upload = true;  // (to the glass after the game's step: its GL state is put back after that only)
            g_phone_redraw = false;
            g_phone_drawn_at = now;
        }
    }
}

// What the game gets of the controllers while the phone is out in play (nothing of the hand that holds it, no trigger
// or button of the other: its stick and grip stay), and after it is put away, until everything is let go.
void phone_mute(quest::Controls& k) {
    const auto hand = [&](int h, bool all) {
        (h == 0 ? k.left_trigger : k.right_trigger) = 0;
        (h == 0 ? k.x : k.a) = (h == 0 ? k.y : k.b) = false;
        (h == 0 ? k.left_click : k.right_click) = false;
        if (!all) return;
        (h == 0 ? k.left_grip : k.right_grip) = 0;
        (h == 0 ? k.left_x : k.right_x) = (h == 0 ? k.left_y : k.right_y) = 0;
    };
    if (g_phone_held) {
        hand(g_phone_hand, true);
        hand(1 - g_phone_hand, false);
        return;
    }
    if (!g_phone_linger) return;
    const bool any = k.left_trigger > 0.3f || k.right_trigger > 0.3f || k.a || k.b || k.x || k.y || k.left_click ||
                     k.right_click || (g_phone_linger_fists && (k.left_grip > 0.35f || k.right_grip > 0.35f));
    if (!any) {
        g_phone_linger = false;
        return;
    }
    hand(0, false);
    hand(1, false);
    if (g_phone_linger_fists) k.left_grip = k.right_grip = 0;
}

void menu_button(JNIEnv* env, quest::FrameInfo& fi, double now) {
    const bool m = fi.controls.menu;
    if (m && !g_menu_button) {
        g_menu_button = true;
        g_menu_button_since = now;
        g_menu_button_long = false;
    }
    if (m && g_menu_button && !g_menu_button_long && now - g_menu_button_since >= 1.0) {
        g_menu_button_long = true;
        if (g_opts_shown) {
            options_close(env);
        } else if (options_open(env, fi)) {
            haptic(0, 0.35f, 0.03f, kFeelMenu);
            haptic(1, 0.35f, 0.03f, kFeelMenu);
        } else {
            g_menu.note("The VR options could not open here: they are in the launcher's Options.", 4.0, now);
        }
    }
    if (!m && g_menu_button) {
        g_menu_button = false;
        if (!g_menu_button_long) {
            if (g_opts_shown) {
                options_close(env);
            } else {
                g_start_until = now + 0.1;
            }
        }
    }
    fi.controls.menu = !g_opts_shown && now < g_start_until;
}

// ---------------------------------------------------------------------------------------------------------------
// Pictures to the headset

void blit_to(GLuint src_fbo, int sw, int sh, GLuint dst_tex, int dw, int dh) {
    if (dst_tex == 0 || src_fbo == 0) {
        return;
    }
    if (g_blit_fbo == 0) {
        glGenFramebuffers(1, &g_blit_fbo);
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_blit_fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst_tex, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, src_fbo);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBlitFramebuffer(0, 0, sw, sh, 0, 0, dw, dh, GL_COLOR_BUFFER_BIT, (sw == dw && sh == dh) ? GL_NEAREST : GL_LINEAR);
}

// Each 3D frame: the eyes' pictures kept small (half the game's size), for the world behind the phone.
// The views the eyes' targets were drawn from: the headset turns each picture to its eye from it, the webs and the hands'
// touch read the pictures by it (a frame the game drew nothing: the last frame's, kept). 0.6.4, the game's frustum
// (corr_from_camera): each eye's place, the camera's turn, the camera's own field of view; Eye test 4 the eyes' centre.
void eyes_drawn_views(const quest::FrameInfo& fi, const glx::Camera& cam) {
    const EyesFrame& ef = g_eyes_frame;
    const bool game_frustum = ef.owned && (ef.way == kWayGameFrustum || ef.way == kWayGameOwn) && ef.fov[1] > ef.fov[0] &&
                              ef.fov[2] > ef.fov[3];
    for (int e = 0; e < 2; e++) {
        const int as = g_settings.eye_test == 1 || g_settings.eye_test == 2 ? 0 : g_settings.eye_test == 3 ? 1 : e;
        if (game_frustum) {
            // the camera's turn in tracking's space: the eye's own less its turn against the camera
            Quat q = fi.eye[as].orientation * quest::conjugate(ef.to_cam[as]);
            const float ql = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
            if (ql > 1e-6f && std::isfinite(ql)) q = Quat{q.x / ql, q.y / ql, q.z / ql, q.w / ql};
            const bool centre = ef.way == kWayGameOwn || ef.mono;  // (drawn from the camera itself)
            const Vec3 at = centre ? (fi.eye[0].position + fi.eye[1].position) * 0.5f : fi.eye[as].position;
            g_drawn_pose[e] = Pose{at, q};
            std::copy(ef.fov, ef.fov + 4, g_drawn_fov[e]);
            continue;
        }
        g_drawn_pose[e] = fi.eye[as];
        std::copy(fi.fov[as], fi.fov[as] + 4, g_drawn_fov[e]);
        if (g_settings.eye_test == 4 && cam.valid) {  // the game's own picture: its own field of view
            const float ax = std::atan(1.0f / std::max(0.05f, std::fabs(cam.projection.at(0, 0))));
            const float ay = std::atan(1.0f / std::max(0.05f, std::fabs(cam.projection.at(1, 1))));
            g_drawn_pose[e] = fi.head;
            g_drawn_fov[e][0] = -ax, g_drawn_fov[e][1] = ax, g_drawn_fov[e][2] = ay, g_drawn_fov[e][3] = -ay;
        }
    }
    g_drawn_valid = true;
}

// 0.6.4: the eyes over 10 s, the proof of the way they are drawn (see vr/eye_frustum.h): frames of each way, the camera
// draws given an eye's matrix, the draws on the scene's screen-sized pictures left as the game drew them (its passes,
// and with depth on: anything it placed by the screen), the pictures' field of view and how far apart they were drawn.
void eyes_count(const glx::FrameResult& res) {
    const EyesFrame& ef = g_eyes_frame;
    g_eyes_frames[std::clamp(ef.way, 0, 3)]++;
    if (ef.mono) g_eyes_mono++;
    g_eyes_drawn++;
    g_eyes_corrected += res.corrected_draws;
    g_eyes_plain += res.plain_draws;
    g_eyes_plain_depth += res.plain_depth_draws;
    g_eyes_fov_h = (g_drawn_fov[0][1] - g_drawn_fov[0][0]) * 180.0f / quest::kPi;
    g_eyes_fov_v = (g_drawn_fov[0][2] - g_drawn_fov[0][3]) * 180.0f / quest::kPi;
}
void eyes_report() {
    if (g_eyes_drawn <= 0) return;
    const double n = static_cast<double>(g_eyes_drawn);
    LOGI("vr: the eyes over 10 s (eye test %d): %ld frames the game's own frustum from each eye's place (%ld of them with "
         "no offset: the projection's y sign not known yet), %ld each eye's own frustum (a camera the hook left as the "
         "game had it, or eye test 5), %ld the game's own picture, %ld other; a frame: %.0f camera draws given the eye's "
         "matrix, %.1f on the scene's pictures left as the game drew them (%.1f of them with depth on); the pictures "
         "%.0f x %.0f deg, drawn %.2f cm either side of the eyes' centre",
         g_settings.eye_test, g_eyes_frames[kWayGameFrustum], g_eyes_mono, g_eyes_frames[kWayEyeFrustum],
         g_eyes_frames[kWayGameOwn], g_eyes_frames[kWayNone], g_eyes_corrected / n, g_eyes_plain / n,
         g_eyes_plain_depth / n, g_eyes_fov_h, g_eyes_fov_v, g_eyes_frame.offset_cm);
    for (long& v : g_eyes_frames) v = 0;
    g_eyes_mono = g_eyes_corrected = g_eyes_plain = g_eyes_plain_depth = g_eyes_drawn = 0;
}

void keep_snapshot(const quest::FrameInfo& fi) {
    const int gw = glx::target_width(glx::kLeft), gh = glx::target_height(glx::kLeft);
    const int w = std::max(2, gw / 2), h = std::max(2, gh / 2);
    if (w != g_snap_w || h != g_snap_h) {
        for (int e = 0; e < 2; e++) {
            if (g_snap_tex[e] != 0) {
                glDeleteTextures(1, &g_snap_tex[e]);
                glDeleteFramebuffers(1, &g_snap_fbo[e]);
            }
            glGenTextures(1, &g_snap_tex[e]);
            glBindTexture(GL_TEXTURE_2D, g_snap_tex[e]);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
            glGenFramebuffers(1, &g_snap_fbo[e]);
            glBindFramebuffer(GL_FRAMEBUFFER, g_snap_fbo[e]);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_snap_tex[e], 0);
        }
        g_snap_w = w;
        g_snap_h = h;
        g_snap_valid = false;
    }
    for (int e = 0; e < 2; e++) {
        blit_to(glx::target_framebuffer(e == 0 ? glx::kLeft : glx::kRight), gw, gh, g_snap_tex[e], w, h);
        g_snap_pose[e] = g_drawn_valid ? g_drawn_pose[e] : fi.eye[e];  // (0.6.4: the view it was drawn from)
        std::copy(g_drawn_valid ? g_drawn_fov[e] : fi.fov[e], (g_drawn_valid ? g_drawn_fov[e] : fi.fov[e]) + 4,
                  g_snap_fov[e]);
    }
    g_snap_valid = true;
}

bool start_headset(JNIEnv* env) {
    g_xr_tried = true;
    jobject activity = g_revived != nullptr && g_fid_game != nullptr ? env->GetStaticObjectField(g_revived, g_fid_game)
                                                                      : nullptr;
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        activity = nullptr;
    }
    if (activity == nullptr) {
        LOGE("vr: the game's activity is not known: no headset");
        return false;
    }
    g_activity = env->NewGlobalRef(activity);
    env->DeleteLocalRef(activity);
    quest::set_android_context(g_vm, g_activity);
    g_headset = quest::make_headset([](int level, const char* text) {
        logf(level >= 2 ? kError : level == 1 ? kWarn : kInfo, "%s", text);
    });
    quest::XrSettings xs;
    xs.refresh_hz = g_settings.refresh;
    xs.resolution = 1.0f;
    xs.panel_width = glx::game_width();
    xs.panel_height = glx::game_height();
    xs.space_warp = g_settings.space_warp != 0;  // off: the extension is not even set up
    xs.cpu_level = g_settings.cpu_level;
    xs.gpu_level = g_settings.gpu_level;
    xs.foveation = g_settings.foveation;
    xs.sharpen = g_settings.sharpen;
    std::string why;
    if (g_headset == nullptr || !g_headset->start(xs, why)) {
        LOGE("vr: the headset could not start: %s", why.c_str());
        delete g_headset;
        g_headset = nullptr;
        return false;
    }
    configure_motion();
    glx::set_corr_source(&corr_from_camera);
    // the scene in the eye's own shape (gl/scene_size.h): before the game makes its first surfaces
    int eye_w = 0, eye_h = 0;
    g_headset->target_size(quest::kTargetLeftEye, eye_w, eye_h);
    const glx::SceneSize scene = glx::scene_size(glx::game_height(), eye_w, eye_h);
    glx::set_scene_size(scene.w, scene.h);
    LOGI("vr: the headset started (game screen %dx%d; an eye %dx%d, the scene drawn at %dx%d for it)", glx::game_width(),
         glx::game_height(), eye_w, eye_h, scene.w, scene.h);
    return true;
}

void leave(JNIEnv* env) {
    LOGI("vr: the headset session ended: leaving");
    if (g_activity != nullptr) {
        jclass cls = env->GetObjectClass(g_activity);
        jmethodID finish = env->GetMethodID(cls, "finishAndRemoveTask", "()V");
        if (finish != nullptr) {
            env->CallVoidMethod(g_activity, finish);
        }
        env->ExceptionClear();
        env->DeleteLocalRef(cls);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The natives

void j_init(JNIEnv* env, jclass cls) {
    glx::enter_gl_thread();
    if (g_nat.init != nullptr) g_nat.init(env, cls);
}

void j_init_gl(JNIEnv* env, jclass cls) {
    glx::enter_gl_thread();
    // a new GL context: the port's own GL objects of the old one are gone with it
    g_overlay.reset();
    g_phone_gl.reset();
    g_phone_redraw = true;
    g_phone_drawn_at = -10;
    g_warp.reset();
    minimap::gl_reset();
    g_snap_tex[0] = g_snap_tex[1] = g_snap_fbo[0] = g_snap_fbo[1] = 0;
    g_snap_w = g_snap_h = 0;
    g_snap_valid = false;
    g_blit_fbo = 0;
    if (g_nat.init_gl != nullptr) g_nat.init_gl(env, cls);
}

void j_resize(JNIEnv* env, jclass cls, jint width, jint height) {
    glx::enter_gl_thread();
    const int h = (g_settings.render_height / 2) * 2;
    const int w = ((h * 16 / 9) / 2) * 2;
    glx::set_game_size(w, h);
    LOGI("vr: the window is %dx%d; the game draws at %dx%d", width, height, w, h);
    if (g_nat.resize != nullptr) g_nat.resize(env, cls, w, h);
}

// The static fields, looked up at the first frame: a lookup initializes its class, which is not done while the library
// loads (the game's activity has made them by now).
void find_fields(JNIEnv* env) {
    g_fid_action = static_field(env, g_gl_activity, "C", "Z");
    g_fid_listening = static_field(env, g_std_hid, "e", "Z");
    g_fid_game = static_field(env, g_revived, "game", "Landroid/app/Activity;");
}

// 0.6.3 the web hand (web_strand.h WebHand): the thwip as the trigger shoots, the fist round the line once it holds.
struct HandPose {
    WebHand web = WebHand::kNone;
    double since = -10, shot_until = -10;
    float curl[5] = {0.1f, 0.05f, 0.05f, 0.05f, 0.05f};
    bool made = false;
};
HandPose g_hand_pose[2];

// The fingers the hand is to have now (thumb, first, middle, ring, little; 0 open, 1 a fist).
void wanted_curls(const quest::FrameInfo& fi, int h, float curl[5]) {
    const quest::Controls& c = fi.controls;
    const float trig = h == 0 ? c.left_trigger : c.right_trigger;
    const float grip = h == 0 ? c.left_grip : c.right_grip;
    const bool finger = h == 0 ? c.left_first_touch : c.right_first_touch;
    const bool thumb = h == 0 ? c.left_thumb_touch : c.right_thumb_touch;
    const bool pressed = h == 0 ? (c.x || c.y || c.left_click) : (c.a || c.b || c.right_click);
    if (g_phone_held && h == g_phone_hand) {  // 0.6.2: the hand that holds the phone, round it
        curl[0] = 0.45f, curl[1] = 0.55f;
        curl[2] = curl[3] = curl[4] = 0.62f;
        return;
    }
    if (g_phone_held && fi.hand_valid[h] && fi.hand_valid[g_phone_hand] && !g_motion.fist(h) &&
        quest::length(fi.hand_grip[h].position - fi.hand_grip[g_phone_hand].position) < 0.45f) {
        // 0.6.4: the other hand near the phone: its first finger out to tap it, the rest folded
        curl[0] = 0.50f, curl[1] = std::clamp(trig, 0.0f, 1.0f) * 0.5f;
        curl[2] = curl[3] = curl[4] = 0.85f;
        return;
    }
    // 0.6.3 (the owner, standing): the grip alone is ALWAYS a full fist, whatever the finger does on the trigger
    if (g_motion.fist(h)) {
        curl[0] = 0.85f;
        curl[1] = curl[2] = curl[3] = curl[4] = 1.0f;
        return;
    }
    if (g_hand_pose[h].web != WebHand::kNone) {
        web_hand_curls(g_hand_pose[h].web, curl);
        return;
    }
    const float closed = std::clamp(grip / 0.5f, 0.0f, 1.0f);  // on the way to the fist, all the fingers together
    curl[0] = std::max(pressed ? 0.85f : thumb ? 0.55f : 0.12f, 0.85f * closed);
    curl[1] = std::max({closed, trig * 0.9f, finger ? 0.25f : 0.0f});
    curl[2] = curl[3] = curl[4] = 0.05f + 0.95f * closed;
}

// Each frame, after the controllers went to the game: what each hand does with its web, and its fingers eased there.
void step_hand_poses(const quest::FrameInfo& fi, const MotionEvents& mev, bool play, double now, float dt) {
    for (int h = 0; h < 2; h++) {
        HandPose& p = g_hand_pose[h];
        const float trig = h == 0 ? fi.controls.left_trigger : fi.controls.right_trigger;
        if (mev.thwipped[h]) p.shot_until = now + 0.30;
        WebHand want = WebHand::kNone;
        if (play && !(g_phone_held && h == g_phone_hand)) {
            WebLine line;
            const bool seen = engine_camera_web_line(h, line);
            if (g_phys[h].rope.live()) {  // 0.6.4: his own web: the web pose as it flies, then the hand closes on it
                want = g_phys[h].rope.holding() ? WebHand::kHold : WebHand::kShoot;
            } else if (g_take[h].on) {  // ... or the other hand's, taken hold of
                want = WebHand::kHold;
            } else if (mev.swing_hand == h) {
                // the web holds: the game's line says so; no line read: he has swung on it for a moment
                const bool holds = (seen && line.state == 2) || (!seen && g_body_state == kMoveSwinging);
                want = holds ? WebHand::kHold : WebHand::kShoot;
            } else if (now < p.shot_until || trig > 0.15f) {
                want = WebHand::kShoot;
            }
        }
        // the thwip is seen before the hand closes, however fast the web catches
        if (want == WebHand::kHold && p.web != WebHand::kHold && (p.web != WebHand::kShoot || now - p.since < 0.14)) {
            want = WebHand::kShoot;
        }
        if (want != p.web) {
            p.web = want;
            p.since = now;
        }
        float to[5];
        wanted_curls(fi, h, to);
        const float k = p.made ? std::min(1.0f, dt / 0.045f) : 1.0f;
        for (int i = 0; i < 5; i++) p.curl[i] += (to[i] - p.curl[i]) * k;
        p.made = true;
    }
}

HandInput hand_input(const quest::FrameInfo& fi, int h) {
    HandInput hi;
    hi.valid = fi.hand_valid[h];
    hi.grip = fi.hand_grip[h];
    if (g_hand_pose[h].made) std::copy(g_hand_pose[h].curl, g_hand_pose[h].curl + 5, hi.curl);
    else wanted_curls(fi, h, hi.curl);
    hi.point = false;  // (0.6.3: no point while gripped, ever)
    return hi;
}

// Where the frame is: for a crash's record, and in the log for the first frames.
void mark(const char* where) {
    crash::set_phase(where);
    if (g_frames <= 2) LOGI("vr: frame %ld: %s", g_frames, where);
}

// 0.6.1: what he is doing (body_state.h Move: the IK's Targets.body_state, the near plane), after each step: the game's
// own state machine (player_move_step: its innermost state's type). Where the machine says nothing for longer than a
// passing state, or cannot be read, 0.6.0's guess: his speed from his position (player+0x20), his lean from the head
// over his model's root against the world's up (+Z: 19.1), a swing held is a swing. His height feeds the fall meter
// (a landing is felt by how fast he fell).
float g_body_prev[3] = {};
bool g_body_prev_valid = false;
double g_body_prev_t = 0;
bool g_body_swinging = false;                // a web swing held (the motion's)
long g_body_counts[6] = {};                  // steps in each Move (unknown first), for the 10 s log
long g_body_from_game = 0;                   // ... the game's own word (not the guess)
FallMeter g_fall;
double g_fall_at = -100;                     // its last height (the meter is current within 0.5 s of it)
float g_fall_most = 0;                       // the 10 s log: the fastest fall seen (m/s)
long g_landings_felt = 0;                    // ... landings felt, the fastest fall among them (m/s, -1 not known)
float g_landing_fell_most = -1;
// the 10 s log: his model's own up (its root node's) off the world's, on a wall [1] and elsewhere [0] (degrees): does
// it tell a wall? (body_state's guess could use it; unproven until a test)
long g_model_up_n[2] = {};
double g_model_up_sum[2] = {};

// 0.6.3: his speed and its change over the last few steps (world axes, metres), for the web's pull (body_motion of the
// owner's GameCube port).
struct BodyMotion {
    struct At { double t; float p[3], v[3]; };
    At ring[8] = {};
    long n = 0;
    float vel[3] = {}, acc[3] = {};
    bool known = false;
    void step(const float pos[3], float per_metre, double now) {
        const At* last = n > 0 ? &ring[(n - 1) % 8] : nullptr;
        if (last != nullptr && now - last->t < 1e-3) return;
        At a{now, {pos[0] / per_metre, pos[1] / per_metre, pos[2] / per_metre}, {0, 0, 0}};
        known = false;
        const At* old = n >= 3 ? &ring[(n - 3) % 8] : nullptr;
        if (old != nullptr && now - old->t < 0.4) {
            const float span = static_cast<float>(now - old->t);
            float fast = 0;
            for (int i = 0; i < 3; i++) {
                a.v[i] = (a.p[i] - old->p[i]) / span;
                fast += a.v[i] * a.v[i];
            }
            if (fast > 120.0f * 120.0f) {  // a teleport or a respawn
                n = 0;
                return;
            }
            std::copy(a.v, a.v + 3, vel);
            if (n >= 6) {
                for (int i = 0; i < 3; i++) acc[i] = (a.v[i] - old->v[i]) / span;
                known = true;
            }
        }
        ring[n++ % 8] = a;
    }
};
BodyMotion g_body_motion;

void update_body_state() {
    const double now = now_seconds();
    const float sc = std::max(1.0f, g_settings.world_scale);
    float pos[3];
    const bool have_pos = g_up_known && player_position(pos);
    if (have_pos) {
        if (g_body_prev_valid && now - g_body_prev_t > 1e-3 && now - g_body_prev_t < 0.5) {
            const float dt = static_cast<float>(now - g_body_prev_t);
            float h2 = 0, v = 0;
            for (int i = 0; i < 3; i++) {
                const float d = (pos[i] - g_body_prev[i]) / sc / dt;
                if (i == g_up_axis) v = d * g_up_sign;
                else h2 += d * d;
            }
            // a teleport (a cutscene's cut, a respawn) is no speed
            if (std::sqrt(h2) < 60.0f && std::fabs(v) < 60.0f) {
                const float k = std::min(1.0f, dt / 0.12f);
                g_body_hspeed += (std::sqrt(h2) - g_body_hspeed) * k;
                g_body_vspeed += (v - g_body_vspeed) * k;
            }
        }
        g_body_motion.step(pos, sc, now);
        std::copy(pos, pos + 3, g_body_prev);
        g_body_prev_t = now;
        g_body_prev_valid = true;
        g_fall.step(pos[g_up_axis] * g_up_sign / sc, now);
        g_fall_at = now;
        g_fall_most = std::max(g_fall_most, g_fall.peak);
    } else {
        g_body_prev_valid = false;
        g_body_motion.n = 0;
    }
    // the guess: the lean needs the view the hook gave this step (its head joint and his model's root)
    Move guess = kMoveUnknown;
    const OwnedView ov = engine_camera_owned();
    if (have_pos && ov.valid && ov.frame >= g_frames - 2 && !ov.at_game_camera) {  // (a cutscene's: no head read)
        float axis[3], len = 0;
        for (int i = 0; i < 3; i++) {
            axis[i] = ov.raw_head[i] - ov.root[i];
            len += axis[i] * axis[i];
        }
        len = std::sqrt(len);
        const bool tilt_known = len > 0.3f * sc;
        const float tilt =
            tilt_known ? std::acos(std::clamp(axis[g_up_axis] * g_up_sign / len, -1.0f, 1.0f)) * 57.2958f : 0.0f;
        guess = move_guess(g_body_hspeed, g_body_vspeed, tilt, g_body_swinging, tilt_known);
    }
    const Move m = player_move_step(guess, now);
    g_body_state = m == kMoveUnknown ? kMoveStanding : m;
    g_body_counts[std::clamp(m + 1, 0, 5)]++;
    if (m != kMoveUnknown && player_move_from_game()) g_body_from_game++;
    float mu[3];
    if (m != kMoveUnknown && player_model_up(mu)) {
        const int k = m == kMoveWall ? 1 : 0;
        g_model_up_n[k]++;
        g_model_up_sum[k] += std::acos(std::clamp(mu[g_up_axis] * g_up_sign, -1.0f, 1.0f)) * 57.2958;
    }
}

void web_haptics(const quest::FrameInfo& fi, const MotionEvents& mev, bool play, double now, float dt) {
    static int s_state[2] = {0, 0};
    static Vec3 s_hand[2];
    static float s_hand_speed[2] = {0, 0};
    const int hold = mev.swing_hand;
    const DriveState drive = swing_drive_state();
    for (int h = 0; h < 2; h++) {
        WebLine line;
        const WebRope& rope = g_phys[h].rope;  // (0.6.4 Physics: the port's own web before the game's line)
        const int state = !play ? 0 : rope.holding() ? 2 : rope.live() ? 1 : engine_camera_web_line(h, line) ? line.state : 0;
        if (state == 1 && s_state[h] != 1) {  // the line leaves the wrist
            clip(h, now, 0.60f, 0.02f, 0.05f, kFeelSwing);
            g_web_shot_n[h]++;
        }
        if (state == 2 && s_state[h] != 2) {  // it catches
            clip(h, now, 0.90f, 0.05f, 0.08f, kFeelSwing);
            g_web_held_n[h]++;
        }
        const bool was_held = s_state[h] == 2;
        s_state[h] = state;
        // how fast the player draws that hand in toward their body (the line hauled on), m/s
        const Vec3 at = fi.hand_grip[h].position - fi.head.position;
        const float v = fi.hand_valid[h] && dt > 1e-3f ? quest::length(at - s_hand[h]) / dt : 0.0f;
        s_hand[h] = at;
        s_hand_speed[h] += (std::min(v, 6.0f) - s_hand_speed[h]) * std::min(1.0f, dt / 0.06f);
        Floor& f = g_floor[h][1];
        f = Floor{0.0f, kFeelSwing};
        WebTension& t = g_tension[h];
        const bool holds_it = rope.state == RopeState::kSwinging || g_take[h].on;  // (Physics: either hand, or both)
        const bool on_web =
            play && (holds_it || (hold == h && (state == 2 || (state == 0 && g_body_state == kMoveSwinging))));
        if (on_web) {
            float w = 1.0f, speed = 0;
            if (g_body_motion.known) {
                float a2 = 0, s2 = 0;
                for (int i = 0; i < 3; i++) {
                    const float a = g_body_motion.acc[i] + (i == g_up_axis ? 9.81f * g_up_sign : 0.0f);
                    a2 += a * a;
                    s2 += g_body_motion.vel[i] * g_body_motion.vel[i];
                }
                w = std::min(std::sqrt(a2) / 9.81f, 6.0f);
                speed = std::sqrt(s2);
                if (holds_it && drive.riding && drive.pull[h] < 1.0f) w = std::min(w, 0.4f);  // the other hand bears him
                g_weights_most = std::max(g_weights_most, w);
            }
            if (t.step(w, speed, std::max(0.0f, s_hand_speed[h] - 0.4f))) {
                clip(h, now, 0.95f, 0.06f, 0.06f, kFeelSwing);  // the tug: the web went taut
                g_tugs++;
            }
            f.amp = t.amp * web_grain(now);
            g_tension_most = std::max(g_tension_most, t.amp);
            g_tension_frames++;
        } else {
            if (t.frames > 0 || was_held) {  // let go: the line snaps away
                clip(h, now, t.taut ? 0.60f : 0.40f, 0.025f, 0.04f, kFeelSwing);
                clip(1 - h, now, 0.15f, 0.02f, 0.02f, kFeelSwing);
            }
            t.clear();
        }
        // hauling himself up on a web: the line strains in that hand, then gives
        if (play && h == g_web_pull_hand && now < g_web_pull_until) {
            const float left = static_cast<float>((g_web_pull_until - now) / 0.8);
            f.amp = std::max(f.amp, (0.35f + 0.55f * left) * web_grain(now));
        }
    }
}

// 0.6.3 his moves felt: the jump off the ground, a wall caught, a flip, the wind of a dive (landings, steps, webs and
// blows have their own).
void move_haptics(const MotionEvents& mev, bool play, double now) {
    static int s_was = kMoveStanding;
    static double s_jumped = -10, s_walled = -10;
    const int is = play ? static_cast<int>(g_body_state) : static_cast<int>(kMoveStanding);
    const bool from_ground = s_was == kMoveStanding || s_was == kMoveRunning || s_was == kMoveWall;
    if (play && is == kMoveAir && from_ground && g_body_vspeed > 1.5f && now - s_jumped > 0.5) {
        s_jumped = now;  // his legs push off
        clip(0, now, 0.35f, 0.02f, 0.06f, kFeelSwing);
        clip(1, now, 0.35f, 0.02f, 0.06f, kFeelSwing);
    }
    if (play && is == kMoveWall && s_was != kMoveWall && now - s_walled > 0.5) {
        s_walled = now;  // both hands slap the wall
        clip(0, now, 0.65f, 0.04f, 0.10f, kFeelSwing);
        clip(1, now, 0.65f, 0.04f, 0.10f, kFeelSwing);
    }
    s_was = is;
    if (mev.flip != 0) {
        clip(0, now, 0.30f, 0.05f, 0.20f, kFeelSwing);
        clip(1, now, 0.30f, 0.05f, 0.20f, kFeelSwing);
    }
    const float wind = play && is == kMoveAir ? wind_feel(std::max(0.0f, -g_body_vspeed), g_body_hspeed, now) : 0.0f;
    for (int h = 0; h < 2; h++) g_floor[h][2] = Floor{wind, kFeelSwing};
    g_wind_frames += wind > 0.02f ? 1 : 0;
}

// The room's point of a world one (lin is a turn times the scale: its inverse is its transpose over the scale squared),
// and the world's of a room one.
Vec3 room_of(const WorldFromRoom& w, const float p[3]) {
    const float s2 = std::max(1e-6f, w.scale * w.scale);
    const float d[3] = {p[0] - w.t[0], p[1] - w.t[1], p[2] - w.t[2]};
    return Vec3{(w.lin[0] * d[0] + w.lin[3] * d[1] + w.lin[6] * d[2]) / s2,
                (w.lin[1] * d[0] + w.lin[4] * d[1] + w.lin[7] * d[2]) / s2,
                (w.lin[2] * d[0] + w.lin[5] * d[1] + w.lin[8] * d[2]) / s2};
}
void world_of(const WorldFromRoom& w, const Vec3& p, float out[3]) {
    for (int i = 0; i < 3; i++) out[i] = w.lin[3 * i] * p.x + w.lin[3 * i + 1] * p.y + w.lin[3 * i + 2] * p.z + w.t[i];
}

void phys_web_drop(PhysWeb& p) {
    p.rope.state = RopeState::kNone;
    p.placed = false;
    p.ask = 0;
}

// 0.6.4 Physics swinging, before the game's step (after the controllers): the webs that bear him from now on and the ones
// let go, and what his swing hangs from: swing_drive.h moves him on every web a hand holds, and the game's own swing (his
// animation, the turn of his body) has the end of one of them as its pivot (game_events.h set_swing_anchor).
void phys_webs_pulled(const MotionEvents& mev, bool play, double now) {
    const float sc = std::max(1.0f, g_settings.world_scale);
    const bool quiet = !g_physics_on || !play || player_fighting();  // no webs in the game's fights, as the motion has it
    for (int h = 0; h < 2; h++) {
        PhysWeb& p = g_phys[h];
        const int o = 1 - h;
        p.cut = false;
        if (mev.web_let_go[h]) {
            if (g_take[o].on && p.rope.holding() && !quiet) {  // the other hand has it: the web is that hand's now
                g_phys[o] = p;
                g_phys[o].by_grip = true;
                g_phys[o].hold_id = g_take[o].id;
                g_phys[o].hand_known = false;
                g_phys[o].haul = 0;
                g_take[o] = WebTake{};
                p = PhysWeb{};
                g_ps.handed++;
            } else {
                p.rope.let_go(now);
                g_ps.let_go[h]++;
            }
        }
        if (mev.web_pulled[h]) {
            p.rope.swing();
            p.pulled_at = now;
            p.swung = false;
            p.out_since = -1;
            p.to_game = 0;
            p.hold_id = ++g_hold_ids;
            g_ps.pulled[h]++;
            // off the ground: the pull throws him to the web, as a zip does (a swing from the street needs a start)
            const bool feet = g_body_state == kMoveStanding || g_body_state == kMoveRunning || g_body_state == kMoveWall;
            float at[3];
            if (g_physics_on && feet && p.placed && player_position(at)) {
                float z[3], l = 0;
                for (int i = 0; i < 3; i++) z[i] = p.end_w[i] - at[i] - g_drive.hold[h].hand[i], l += z[i] * z[i];
                l = std::sqrt(l);
                const float speed = std::clamp(5.0f + 3.0f * mev.pull_speed[h], 8.0f, kZipMost);
                for (float& v : z) v *= speed / std::max(l, 1.0f);
                if (l > sc) swing_drive_zip(z);
                g_yank[h].clear();
                g_yank[h].last = now;  // (this pull is spent)
                clip(h, now, 1.00f, 0.07f, 0.12f, kFeelSwing);
            }
        }
        if (p.by_grip && p.rope.live() && (quiet || g_grip_now[h] < 0.35f)) {
            p.rope.let_go(now);
            p.by_grip = false;
            g_ps.let_go[h]++;
            clip(h, now, 0.40f, 0.02f, 0.03f, kFeelSwing);
        }
        if (quiet) g_take[h] = WebTake{};
    }
    bool on = false;
    int bears = -1;
    for (int h = 0; h < 2; h++) {
        PhysWeb& p = g_phys[h];
        DriveHold& d = g_drive.hold[h];
        const PhysWeb& q = g_phys[1 - h];
        const bool own = p.rope.state == RopeState::kSwinging && p.placed;
        const bool taken = !own && g_take[h].on && q.rope.state == RopeState::kSwinging && q.placed;
        d.on = g_physics_on && (own || taken);
        if (!d.on) continue;
        d.id = own ? p.hold_id : g_take[h].id;
        const float* end = own ? p.end_w : q.end_w;
        std::copy(end, end + 3, d.anchor);
        if (own && (bears < 0 || h == mev.swing_hand)) bears = h;
    }
    g_drive.physics = g_physics_on;
    g_drive.boosted = g_settings.swing_boost;
    g_drive.per_metre = sc;
    g_drive.up_axis = g_up_axis;
    g_drive.up_sign = g_up_sign;
    swing_drive_set(g_drive);
    if (bears >= 0 && g_physics_on) {
        PhysWeb& p = g_phys[bears];
        float at[3];
        on = g_up_known && player_position(at) && anchor_for_game(p.end_w, at, g_up_axis, g_up_sign, sc);
        // (once he swings on it the pivot stays it, wherever he is under it)
        if (!on && p.anchor_ok && p.swung) on = true;
        p.anchor_ok = on;
        (on ? g_ps.anchor_frames : g_ps.anchor_no)++;
        if (on) set_swing_anchor(true, p.end_w);
    }
    if (!on) set_swing_anchor(false, nullptr);
}

// ... and after the step (the room and the world as they lie now): a web shot leaves the wrist, flies, catches or falls
// away; the swing's end. `seen`: the view is his own this frame.
void phys_webs_frame(const quest::FrameInfo& fi, const MotionEvents& mev, bool seen, double now, float dt) {
    const SwingAnchorStats sa = swing_anchor_stats();
    g_ps.enters += sa.enters, g_ps.pivots += sa.pivots, g_ps.lines += sa.lines, g_ps.refused += sa.refused;
    if (sa.pivots > 0) g_ps.rope = sa.rope_units / std::max(1.0f, g_settings.world_scale);
    if (g_up_known && (g_body_state == kMoveStanding || g_body_state == kMoveRunning) && g_body_prev_valid) {
        g_ground_up = g_body_prev[g_up_axis] * g_up_sign / std::max(1.0f, g_settings.world_scale);
        g_ground_at = now;
    }
    const WorldFromRoom w = seen ? overlay_world() : WorldFromRoom{};
    const int type = player_move_type();
    const DriveState drive = swing_drive_state();
    if (w.valid) {
        // the stick as a way in the world (where the head looks is ahead), or, left alone, the way the web hand points
        const auto level = [](Vec3 v) {
            v.y = 0;
            const float l = quest::length(v);
            return l > 0.2f ? v * (1.0f / l) : Vec3{0, 0, 0};
        };
        const auto to_world = [&w](const Vec3& v, int i) {
            return w.lin[3 * i] * v.x + w.lin[3 * i + 1] * v.y + w.lin[3 * i + 2] * v.z;
        };
        const Vec3 ahead = level(quest::rotate(fi.head.orientation, Vec3{0, 0, -1}));
        const Vec3 right = level(quest::rotate(fi.head.orientation, Vec3{1, 0, 0}));
        const float sx = fi.controls.left_x, sy = fi.controls.left_y, push = std::sqrt(sx * sx + sy * sy);
        Vec3 way{0, 0, 0};
        if (push > 0.2f) {
            way = (right * sx + ahead * sy) * (1.0f / std::max(1.0f, push));
        } else if (g_settings.swing_steer && mev.swing_hand >= 0 && fi.hand_valid[mev.swing_hand]) {
            way = level(quest::rotate(fi.hand_aim[mev.swing_hand].orientation, Vec3{0, 0, -1})) * 0.5f;
        }
        for (int i = 0; i < 3; i++) g_drive.steer[i] = to_world(way, i) / std::max(1e-3f, w.scale);
        // each hand from his point: as it is to the head, the head standing over it (his animation does not pull on ropes)
        for (int h = 0; h < 2; h++) {
            if (!g_frame_hands_valid || !g_frame_hand[h].valid) continue;
            const Vec3 d = g_frame_hand[h].grip.position - fi.head.position;
            for (int i = 0; i < 3; i++) {
                g_drive.hold[h].hand[i] = to_world(d, i) + (i == g_up_axis ? 1.65f * g_up_sign * w.scale : 0.0f);
            }
        }
    }
    for (int h = 0; h < 2; h++) {
        PhysWeb& p = g_phys[h];
        if (!w.valid) {  // no view of his own (a menu, a shot of the game's): the webs wait a moment, then are gone
            if (p.lost_at < 0) p.lost_at = now;
            if (now - p.lost_at > 0.3 || !g_physics_on) {
                if (p.rope.live()) p.cut = true;  // (R2 lets go too: no web, no swing of the game's own)
                phys_web_drop(p);
            }
            p.hand_known = false;
            continue;
        }
        p.lost_at = -1;
        const HandInput& hi = g_frame_hand[h];
        const bool hand = g_frame_hands_valid && hi.valid;
        Vec3 wrist, fingers, back, shooter;
        if (hand) {
            glove_frame(hi.grip, h == 0, wrist, fingers, back);
            shooter = web_shooter(wrist, fingers, back);
        }
        if (mev.web_shot[h]) p.shot_until = now + 0.3;
        if (mev.web_let_go[h] || !g_physics_on) p.shot_until = -1;
        if (p.shot_until >= now && hand) {
            p.shot_until = -1;
            const Vec3 dir = mev.web_shot[h] ? mev.shot_line[h].dir
                                             : normalize(quest::rotate(fi.hand_aim[h].orientation, Vec3{0, 0, -1}));
            p.rope.shoot(shooter, dir, g_settings.web_attach, now);
            p.placed = false;
            p.ask = ++g_phys_shots;
            p.fine = false;
            p.swung = p.anchor_ok = p.by_grip = p.stood = false;
            p.hold_id = 0;
            p.pull_was = 0;
            p.to_game = 0;
            g_take[h] = WebTake{};  // (that hand has its own web now)
            g_yank[h].clear();
            g_ps.shots[h]++;
            game_sound("ev_mc_web_shot");
        }
        if (p.rope.state == RopeState::kNone) {
            p.haul = 0;
            p.hand_known = false;
            p.placed = false;
            continue;
        }
        if (p.placed) {
            const Vec3 from = room_of(w, p.from_w), end = room_of(w, p.end_w);
            p.rope.place(from, end - from);
        }
        // where it meets the world: the depth's answer, asked again between the two points it lies between
        int id = 0;
        RayAnswer a;
        if (g_overlay.web_answer(h, id, a) && id == p.ask && p.ask != 0) {
            g_ps.answers++;
            if (p.fine) {
                p.rope.answer(a.hit ? a : p.coarse);
                p.ask = 0;
            } else if (a.hit) {
                p.fine = true;
                p.coarse = a;
                p.ask = ++g_phys_shots;
                g_ps.fine++;
            } else if (a.seen >= 4) {
                p.rope.answer(a);
                p.ask = 0;
            } else {
                g_ps.unseen++;  // hardly any of it in the picture: asked on, till it has flown its reach
            }
        }
        if (p.rope.decided || p.rope.state != RopeState::kFlying) p.ask = 0;
        if (!hand) shooter = p.rope.origin;  // (its hand not tracked for now)
        const RopeEvents ev = p.rope.step(shooter, now);
        if (ev.caught) {
            g_ps.caught[h]++;
            g_ps.surface[h] += p.rope.surface ? 1 : 0;
            g_ps.caught_sum += p.rope.span_at_catch;
        }
        if (ev.missed) {
            g_ps.missed[h]++;
            clip(h, now, 0.20f, 0.02f, 0.06f, kFeelSwing);  // it meets nothing and goes slack
            g_menu.hint("hint_web_missed", "That web met nothing to hold: with Webs attach on Buildings only, it must hit something (VR options, Swinging).", now);
        }
        world_of(w, p.rope.origin, p.from_w);
        world_of(w, p.rope.end(), p.end_w);
        p.placed = true;
        // how fast the hand hauls on it: against the body (the head), back along the web
        if (hand) {
            const Vec3 rel = hi.grip.position - fi.head.position;
            if (p.hand_known && dt > 1e-3f && p.rope.holding()) {
                const float v = -dot(rel - p.hand_was, normalize(p.rope.end() - shooter)) / dt;
                p.haul += (std::clamp(v, -4.0f, 4.0f) - p.haul) * std::min(1.0f, dt / 0.05f);
                g_ps.haul_most = std::max(g_ps.haul_most, p.haul);
            } else {
                p.haul = 0;
            }
            p.hand_was = rel;
            p.hand_known = true;
        } else {
            p.hand_known = false;
            p.haul = 0;
        }
        // a web taken over from the hand that shot it bears him as any other: at once in the air
        if (p.by_grip && p.rope.state == RopeState::kHeld && !drive.stood && now - p.pulled_at > 0.4 &&
            (g_body_state == kMoveAir || g_body_state == kMoveSwinging)) {
            p.rope.swing();
            p.pulled_at = now;
            p.swung = false;
            p.out_since = -1;
        }
        p.rope.loose = p.rope.state == RopeState::kSwinging ? drive.loose[h] : 0.0f;
        if (drive.pull[h] > p.pull_was + 14.0f) {  // a jerk on it
            p.rope.tug_at = now;
            p.rope.tug = std::min(1.0f, (drive.pull[h] - p.pull_was) / 60.0f);
        }
        p.pull_was += (drive.pull[h] - p.pull_was) * std::min(1.0f, dt / 0.08f);
        if (drive.stood && p.rope.state == RopeState::kSwinging && now - p.pulled_at > 0.5) {
            p.rope.stand();  // down on something, the web still in hand
            p.stood = true;
            p.pulled_at = now;
            g_ps.stood++;
        }
        if (p.rope.state == RopeState::kHeld && p.rope.length > 65.0f) {  // he left it far behind
            p.rope.let_go(now);
            p.cut = true;
        }
        if (p.rope.state != RopeState::kSwinging) continue;
        if (drive.riding) {  // (his swing is over when the player says so)
            p.swung = true;
            p.out_since = -1;
            continue;
        }
        if (g_physics_on && p.swung && now - p.pulled_at > 0.5 &&
            (g_body_state == kMoveStanding || g_body_state == kMoveRunning)) {
            p.rope.stand();  // he has landed: the web stays in his hand, and bears him again once he leaps or falls
            p.stood = true;
            p.pulled_at = now;
            g_ps.stood++;
            continue;
        }
        // the swing's end: thrown out of it with the web behind him, or back on his feet or a wall, the web lets go (the
        // game would shoot itself a new one, or jump, for as long as the trigger is held: the next web is the player's)
        const bool feet = g_body_state == kMoveStanding || g_body_state == kMoveRunning || g_body_state == kMoveWall;
        if (type == 17 || type == 19) {
            // (past the 0.08 s without R2 of a swing passed to this hand: until then it is the other web's swing)
            p.swung = p.swung || (type == 19 && now - p.pulled_at > 0.12);
            p.out_since = -1;
        } else if (p.swung && (g_body_state != kMoveSwinging || type == 20 || type == 21)) {  // (20, 21: a swing-out)
            if (p.out_since < 0) p.out_since = now;
            float ahead = 0;
            float at[3];
            if (player_position(at) && g_body_motion.known) {
                for (int i = 0; i < 3; i++) {
                    if (i != g_up_axis) ahead += (p.end_w[i] - at[i]) * g_body_motion.vel[i];
                }
            }
            const bool thrown = (type == 20 || type == 21) && ahead <= 0;  // (at once: before the game shoots another)
            if (thrown || (now - p.out_since > 0.12 && (feet || ahead <= 0))) {
                p.rope.let_go(now);
                p.cut = true;
                (feet ? g_ps.cut_land : g_ps.cut_out)++;
            }
        } else if (!p.swung && feet && now - p.pulled_at > 2.0) {  // the game gave no swing here
            p.rope.let_go(now);
            p.cut = true;
            g_ps.cut_land++;
        }
    }
}

// 0.6.4 the hands on the webs, after phys_webs_frame: a free hand's grip closed round the other hand's web takes hold of it;
// a strong yank back along a web that holds is a web zip: thrown to where it sticks, the stronger the faster.
void phys_web_hands(const quest::FrameInfo& fi, bool seen, double now, float dt) {
    static bool s_closed[2] = {false, false};
    static Vec3 s_was[2];
    static bool s_known[2] = {false, false};
    const WorldFromRoom w = seen && g_physics_on ? overlay_world() : WorldFromRoom{};
    const float grip[2] = {fi.controls.left_grip, fi.controls.right_grip};
    for (int h = 0; h < 2; h++) {
        g_grip_now[h] = grip[h];
        const bool closed = grip[h] > (s_closed[h] ? 0.35f : 0.55f);
        const bool pressed = closed && !s_closed[h];
        s_closed[h] = closed;
        const int o = 1 - h;
        PhysWeb& theirs = g_phys[o];
        const bool hands = g_frame_hands_valid && g_frame_hand[h].valid && g_frame_hand[o].valid;
        WebTake& t = g_take[h];
        const bool can = w.valid && theirs.rope.holding() && theirs.placed && !g_phys[h].rope.live();
        if (!can || !closed) {
            if (t.on) clip(h, now, 0.35f, 0.02f, 0.03f, kFeelSwing);
            t.on = false;
        }
        const bool near_it = can && hands && !t.on &&
                             rope_at_hand(g_frame_hand[h].grip.position, g_frame_hand[o].grip.position, theirs.rope.end()) >= 0;
        if (near_it && !t.near_it) clip(h, now, 0.25f, 0.012f, 0.015f, kFeelSwing);  // it is there to take
        t.near_it = near_it;
        if (near_it && pressed) {
            t.on = true;
            t.id = ++g_hold_ids;
            g_yank[h].clear();
            g_ps.taken[h]++;
            clip(h, now, 0.80f, 0.035f, 0.05f, kFeelSwing);
        }
        // the yank
        const bool own = g_phys[h].rope.holding();
        PhysWeb& web = own ? g_phys[h] : theirs;
        const bool holds = w.valid && hands && web.placed && (own || t.on);
        const Vec3 rel = hands ? g_frame_hand[h].grip.position - fi.head.position : Vec3{0, 0, 0};
        if (!holds || !s_known[h] || !(dt > 1e-3f)) {
            g_yank[h].clear();
            g_yank_way[h] = 0;
        } else {
            const Vec3 way = normalize(web.rope.end() - g_frame_hand[h].grip.position);
            const float back = std::clamp(-dot(rel - s_was[h], way) / dt, -10.0f, 10.0f);
            g_yank_way[h] += (back - g_yank_way[h]) * std::min(1.0f, dt / 0.02f);
            const float y = now - web.rope.held_at > 0.06 ? g_yank[h].step(g_yank_way[h], now, dt) : 0.0f;
            if (y > 0 && g_settings.swing_zip) {
                const float speed = zip_speed(y);
                float z[3];
                for (int i = 0; i < 3; i++) {
                    z[i] = (w.lin[3 * i] * way.x + w.lin[3 * i + 1] * way.y + w.lin[3 * i + 2] * way.z) * speed /
                           std::max(1e-3f, w.scale);
                }
                swing_drive_zip(z);
                clip(h, now, 1.00f, 0.09f, 0.16f, kFeelSwing);
                clip(o, now, 0.45f, 0.04f, 0.08f, kFeelSwing);
                web.rope.tug_at = now;
                web.rope.tug = 1;
                game_sound("ev_mc_web_shot");
                g_ps.zips++;
                g_ps.zip_most = std::max(g_ps.zip_most, speed);
            }
        }
        s_was[h] = rel;
        s_known[h] = hands;
    }
}

// The webs to draw this frame (over the game's own lines, web_strands) and the shots the depth is to look along.
void phys_web_strands(OverlayFrame& ov, double now, float dt) {
    for (int h = 0; h < 2; h++) {
        PhysWeb& p = g_phys[h];
        if (p.rope.state == RopeState::kNone || !p.placed || p.lost_at >= 0) continue;
        const HandInput& hi = g_frame_hand[h];
        if (!g_frame_hands_valid || !hi.valid) {
            ov.web[h] = WebStrand{};
            continue;
        }
        Vec3 wrist, fingers, back;
        glove_frame(hi.grip, h == 0, wrist, fingers, back);
        const Vec3 shooter = p.by_grip ? hi.grip.position : web_shooter(wrist, fingers, back);
        const WebStrand game = ov.web[h];
        WebStrand s = p.rope.strand(shooter, now);
        // a web the game could not hang him from (below him, too near): he swings on its own pick, and the strand goes there
        const bool theirs = p.rope.state == RopeState::kSwinging && !p.anchor_ok && game.on && !swing_drive_state().riding;
        p.to_game = std::clamp(p.to_game + (theirs ? dt : -dt) / 0.25f, 0.0f, 1.0f);
        if (game.on && p.to_game > 0) s.to = s.to + (game.to - s.to) * p.to_game;
        ov.web[h] = s;
        g_ps.strand_frames[h] += s.on ? 1 : 0;
        if (p.ask != 0 && p.rope.state == RopeState::kFlying) {
            ov.web_ray[h].on = true;
            ov.web_ray[h].id = p.ask;
            ov.web_ray[h].from = p.rope.origin;
            ov.web_ray[h].dir = p.rope.dir;
            if (p.fine) ov.web_ray[h].lo = p.coarse.lo, ov.web_ray[h].range = p.coarse.hi;
        }
    }
    // a web in both hands: from the lower hand to the upper one, hanging a little, and on from there
    for (int h = 0; h < 2; h++) {
        WebStrand& low = ov.web[1 - h];
        if (!g_take[h].on || !low.on || !g_frame_hands_valid || !g_frame_hand[h].valid) continue;
        const Vec3 at = g_frame_hand[h].grip.position;
        const bool upper = quest::length(low.to - at) < quest::length(low.to - low.from);
        ov.web[h] = low;
        ov.web[h].from = at;
        if (upper) {
            low.to = at;
            low.slack = 0.04f;
        } else {
            ov.web[h].to = low.from;
            ov.web[h].slack = 0.04f;
        }
        g_ps.strand_frames[h]++;
    }
}

// 0.6.3 his webs for the eyes (web_strand.h): from each wrist's shooter to where the game's line ends, both in the room.
void web_strands(WebStrand out[2], bool own, double now) {
    static int s_state[2] = {0, 0};
    static double s_shot[2] = {-10, -10}, s_gone[2] = {-10, -10};
    static Vec3 s_end[2];
    const WorldFromRoom w = own ? overlay_world() : WorldFromRoom{};
    for (int h = 0; h < 2; h++) {
        out[h] = WebStrand{};
        WebLine line;
        const bool seen = w.valid && engine_camera_web_line(h, line) && line.state <= 2;
        if (!w.valid) {
            s_state[h] = 0;
            s_gone[h] = -10;
            continue;
        }
        if (seen) {
            s_end[h] = room_of(w, line.end);
            if (s_state[h] == 0) s_shot[h] = now;
            s_state[h] = line.state;
        } else if (s_state[h] != 0) {
            s_state[h] = 0;
            s_gone[h] = now;
        }
        const float going = seen ? 0.0f : static_cast<float>((now - s_gone[h]) / 0.22);
        const HandInput& hi = g_frame_hand[h];
        if (going >= 1.0f || !g_frame_hands_valid || !hi.valid) continue;
        Vec3 wrist, fingers, back;
        glove_frame(hi.grip, h == 0, wrist, fingers, back);
        WebStrand& s = out[h];
        s.from = web_shooter(wrist, fingers, back);
        s.to = s_end[h];
        const float len = quest::length(s.to - s.from);
        s.on = std::isfinite(len) && len > 0.05f;
        s.out = std::clamp(static_cast<float>((now - s_shot[h]) * 110.0) / std::max(len, 0.1f), 0.0f, 1.0f);
        s.alpha = 1.0f - going;
        s.slack = seen ? (s_state[h] == 2 ? 0.0f : 0.02f * len) : 0.05f * len * going;
        g_strand_frames[h] += s.on ? 1 : 0;
    }
}

// (0.6.1: the player's chest, g_chest: step_chest, near arm_targets' g_body_state)
// the 10 s log: the chest off the head's yaw, and off the room's forward (0.6.0's target), degrees
long g_chest_n = 0;
double g_chest_head_sum = 0, g_chest_room_sum = 0;
float g_chest_head_most = 0, g_chest_room_most = 0;

void step_chest(const quest::FrameInfo& fi, float dt) {
    const Quat q = fi.head.orientation;
    const Vec3 f = quest::rotate(q, Vec3{0, 0, -1}), u = quest::rotate(q, Vec3{0, 1, 0});
    const float fa[3] = {f.x, f.y, f.z}, ua[3] = {u.x, u.y, u.z};
    const float head_yaw = level_yaw(fa, ua);
    float hx = 0, hz = 0;  // the middle of both hands from the head, on the floor (both tracked, else none)
    if (g_frame_hands_valid && g_frame_hand[0].valid && g_frame_hand[1].valid) {
        const Vec3 mid = (g_frame_hand[0].grip.position + g_frame_hand[1].grip.position) * 0.5f - fi.head.position;
        hx = mid.x;
        hz = mid.z;
    }
    g_chest.step(head_yaw, hx, hz, dt);
    g_chest_rel = quest::wrap_angle(g_chest.yaw - g_anchor_yaw);
    g_chest_valid = g_chest.known && std::isfinite(g_chest_rel);
    if (g_chest_valid) {
        const float off_head = std::fabs(quest::wrap_angle(head_yaw - g_chest.yaw)) * 57.2958f;
        const float off_room = std::fabs(g_chest_rel) * 57.2958f;
        g_chest_n++;
        g_chest_head_sum += off_head;
        g_chest_room_sum += off_room;
        g_chest_head_most = std::max(g_chest_head_most, off_head);
        g_chest_room_most = std::max(g_chest_room_most, off_room);
    }
}

// ---- 0.6.1 the game's minimap (option "minimap", vr/minimap.h): 0 on the HUD near an objective, 1 on the wrist, 2
// always on the HUD
minimap::NearObjective g_mm_near;
minimap::WristGlance g_mm_glance;
minimap::Objective g_mm_obj;
minimap::WristDisc g_mm_disc[2];
float g_mm_hud_alpha = 1.0f;  // the HUD's disc this frame (1 as the game draws it)
long g_mm_reads = 0, g_mm_known = 0, g_mm_none = 0, g_mm_unread = 0, g_mm_hidden_frames = 0, g_mm_frames = 0;
long g_mm_wrist_frames = 0;
float g_mm_nearest = -1, g_mm_farthest = -1;

// Each 3D frame, after the HUD's place: the objective read (every 4th frame: guest reads only), the HUD's disc's fade
// and the wrist's glance. The headset's poses (tracking space): the glance is in the room, not the game's world.
void minimap_frame(const quest::FrameInfo& fi, double now) {
    const int mode = std::clamp(g_settings.minimap, 0, 2);
    if (g_frames % 4 == 0 || g_mm_reads == 0) {
        g_mm_obj = minimap::read_objective();
        g_mm_reads++;
        if (g_mm_obj.seen == minimap::Seen::kKnown) {
            g_mm_known++;
            if (g_mm_nearest < 0 || g_mm_obj.metres < g_mm_nearest) g_mm_nearest = g_mm_obj.metres;
            g_mm_farthest = std::max(g_mm_farthest, g_mm_obj.metres);
        } else if (g_mm_obj.seen == minimap::Seen::kNone) {
            g_mm_none++;
        } else {
            g_mm_unread++;
        }
    }
    // the time since the last 3D frame (not the display's period: with smoother motion the game steps every other one)
    static double s_last = -1;
    const float dt = s_last < 0 ? 0.0f : static_cast<float>(now - s_last);
    s_last = now;
    if (mode == 0) {
        g_mm_hud_alpha = g_mm_near.update(dt, g_mm_obj.seen, g_mm_obj.metres, in_combat(now));
    } else {
        g_mm_hud_alpha = mode == 2 ? 1.0f : 0.0f;
    }
    g_mm_frames++;
    if (g_mm_hud_alpha < 0.01f) g_mm_hidden_frames++;
    if (mode == 1) {
        for (int h = 0; h < 2; h++) {
            g_mm_disc[h] = minimap::WristDisc{};
            if (!fi.hand_valid[h]) continue;
            Vec3 wrist, fingers, back;
            glove_frame(fi.hand_grip[h], h == 0, wrist, fingers, back);
            g_mm_disc[h] = minimap::wrist_disc(wrist, fingers, back);
        }
        const Vec3 forward = quest::rotate(fi.head.orientation, Vec3{0, 0, -1});
        g_mm_glance.update(dt, g_mm_disc, fi.head.position, forward);
    } else {
        g_mm_glance = minimap::WristGlance{};
    }
}

// The HUD's copy on the panel: the disc faded (after blit_to). The wrist's picture and layer (drawn into its own image).
void minimap_draw(unsigned panel_tex, int pw, int ph, quest::MinimapLayer& wrist_layer) {
    const unsigned hud = glx::target_texture(glx::kHud);
    if (g_mm_hud_alpha < 0.999f) minimap::fade_panel_disc(panel_tex, pw, ph, hud, g_mm_hud_alpha);
    const int h = g_mm_glance.hand;
    if (std::clamp(g_settings.minimap, 0, 2) != 1 || h < 0 || h > 1 || g_mm_glance.alpha <= 0.0f ||
        !g_mm_disc[h].valid) {
        return;
    }
    const unsigned tex = g_headset->acquire(quest::kTargetMinimap);
    int w = 0, ht = 0;
    g_headset->target_size(quest::kTargetMinimap, w, ht);
    if (tex == 0 || w <= 0 || ht <= 0) return;
    minimap::draw_wrist_disc(tex, w, ht, hud, g_mm_glance.alpha);
    wrist_layer.shown = true;
    wrist_layer.pose = g_mm_disc[h].pose();
    wrist_layer.size = minimap::kWristDiameter;
    g_mm_wrist_frames++;
}

void game_step(JNIEnv* env, jclass cls) {
    crash::set_phase(g_game_steps < kStepsBeforeInput ? "the game's step (one of its first frames)" : "the game's step");
    if (g_game_steps < 3) LOGI("vr: the game's step %ld begins", g_game_steps + 1);
    const double t0 = now_seconds();
    g_nat.step(env, cls);
    const double ms = (now_seconds() - t0) * 1000.0;
    g_steps_ms_total += ms;
    g_step_most = std::max(g_step_most, ms);
    if (ms > 20.0) g_steps_over20++;
    if (ms > 50.0) g_steps_over50++;
    if (g_game_steps < 5) {
        LOGI("vr: the game's step %ld took %.1f ms", g_game_steps + 1, ms);
    } else if (ms > 250.0 && g_steps_slow_told < 60) {
        g_steps_slow_told++;
        LOGI("vr: the game's step %ld took %.0f ms (%s)%s", g_game_steps + 1, ms,
             g_first_3d_at < 0 ? "loading, before the first 3D frame" : "a load or a hitch in play",
             g_steps_slow_told == 60 ? " (the last such line)" : "");
    }
    engine_camera_after_step();          // the game's own camera inputs back (the hook gave the engine the view)
    engine_camera_plan(CamPlan{}, g_frames);  // the next step leaves the camera alone unless its frame plans it
    combat_aim(nullptr, g_frames);  // a line is for the step its frame planned, never a later one
    update_body_state();
    g_game_steps++;
    if (g_game_steps <= 3) LOGI("vr: the game's step %ld is done", g_game_steps);
    if (g_game_steps == kStepsBeforeInput) LOGI("vr: the game has run %ld frames: the controllers reach it now", g_game_steps);
}

// 0.6.4 (the owner: "Meta's screen recording must never freeze or crash the game; pausing, the Quest menu, recording
// and quitting must all work and resume"). Until 0.6.3 the game paused itself when the Android window lost its focus,
// which Meta's recorder, the Quest menu and the keyboard take: it froze under the recorder (build.py now keeps the
// window's focus "had"). The pause the Quest menu wants is the port's now: while the headset does not give the game the
// controllers, in 3D play, the game is HELD: no step (its time stands still), its sound hushed, its last pictures shown
// from the views they were drawn from (the world still under the head). Focus back: it goes on where it was. True: this
// frame was the held one (finished here).
void music_hold(JNIEnv* env, bool on) {  // the phone's music waits with the game (VrSound.hold)
    if (env == nullptr || g_sound_cls == nullptr || g_sound_hold == nullptr) return;
    env->CallStaticVoidMethod(g_sound_cls, g_sound_hold, static_cast<jboolean>(on));
    if (env->ExceptionCheck()) env->ExceptionClear();
}

bool hold_frame(JNIEnv* env, const quest::FrameInfo& fi) {
    const double now = now_seconds();
    const bool hold = !fi.focused && g_eyes_last && g_drawn_valid;
    if (!hold) {
        if (g_held_since >= 0) {
            LOGI("vr: the headset gives the controllers back: the game goes on after %.1f s held (%ld frames)",
                 now - g_held_since, g_held_frames);
            g_held_since = -1;
            sound_feel_hush(false);
            music_hold(env, false);
        }
        return false;
    }
    if (g_held_since < 0) {
        g_held_since = now;
        g_held_frames = 0;
        g_holds++;
        sound_feel_hush(true);
        music_hold(env, true);
        LOGI("vr: the headset took the controllers (the Quest menu, the recorder, a system dialog): the game is held "
             "(no step, its sound hushed, its last pictures kept still) until they come back");
    }
    g_held_frames++;
    crash::set_phase("vr: the game held (the Quest menu)");
    if (fi.should_render) {
        for (int e = 0; e < 2; e++) {
            const quest::Target t = e == 0 ? quest::kTargetLeftEye : quest::kTargetRightEye;
            int w = 0, h = 0;
            g_headset->target_size(t, w, h);
            const unsigned tex = g_headset->acquire(t);
            const int src = g_settings.eye_test == 1 ? 0 : g_settings.eye_test == 3 ? 1 : e;
            if (tex != 0) {
                blit_to(glx::target_framebuffer(src == 0 ? glx::kLeft : glx::kRight), glx::target_width(glx::kLeft),
                        glx::target_height(glx::kLeft), tex, w, h);
            }
        }
    }
    g_warp.none();
    g_headset->finish_frame(fi.should_render, true, quest::PanelLayer{});
    glx::restore_game_state();
    return true;
}

// 0.6.4 the stall watchdog's clock: GameHooks.lastFrame (ms of the uptime clock) each frame the game's thread is in the
// port's; GameHooks's own thread tells the log, with that thread's Java stack, when it stays away over 4 s.
void tell_hooks_frame(JNIEnv* env) {
    if (g_hooks == nullptr || g_fid_hooks_frame == nullptr) return;
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    env->SetStaticLongField(g_hooks, g_fid_hooks_frame,
                            static_cast<jlong>(ts.tv_sec) * 1000 + static_cast<jlong>(ts.tv_nsec / 1000000));
}

// GameHooks.note(String): a line from the game's Java side into this log (any thread)
void j_hooks_note(JNIEnv* env, jclass, jstring text) {
    if (text == nullptr) return;
    const char* s = env->GetStringUTFChars(text, nullptr);
    if (s == nullptr) {
        env->ExceptionClear();
        return;
    }
    LOGI("%s", s);
    env->ReleaseStringUTFChars(text, s);
}

void j_step(JNIEnv* env, jclass cls) {
    glx::enter_gl_thread();
    tell_hooks_frame(env);
    if (!g_xr_tried) {
        crash::thread_init();
        crash::set_phase("vr: starting the headset (OpenXR)");
        find_fields(env);
        // the window is not seen in the headset: its swaps must not wait for the phone screen's refresh
        eglSwapInterval(eglGetCurrentDisplay(), 0);
        start_headset(env);
    }
    if (g_headset == nullptr) {
        game_step(env, cls);  // no headset: the game as it is, on the window
        return;
    }
    if (g_headset->wants_exit()) {
        leave(env);
        game_step(env, cls);
        return;
    }
    quest::FrameInfo fi;
    crash::set_phase("vr: waiting for the headset's frame (OpenXR)");
    if (!g_headset->begin_frame(fi)) {
        return;  // the session is not running: the game waits (begin_frame slept)
    }
    if (hold_frame(env, fi)) return;  // 0.6.4 the Quest menu up in play: the game held
    const double now = now_seconds();
    const float dt = static_cast<float>(std::clamp(fi.frame_seconds, 1.0 / 144.0, 1.0 / 30.0));
    g_frames++;
    crash::set_frame(g_frames);
    mark("vr: the frame's views and input");
    if (fi.views_valid && (!g_anchored || fi.recentred)) {
        recentre(fi.head);
    }
    const bool menus = !static_bool(env, g_gl_activity, g_fid_action, false);
    mark("vr: the Menu button (the VR options)");
    if (fi.focused) menu_button(env, fi, now);
    const QuickActions qa = g_menu.update(fi.controls, now);
    if (qa.recentre && fi.views_valid) {
        recentre(fi.head);
        g_menu.note("View recentred", 2.0, now);
        haptic(0, 0.4f, 0.04f, kFeelMenu);
        haptic(1, 0.4f, 0.04f, kFeelMenu);
    }
    // 0.6.2 (the owner): the view changes only in the VR menu (reload_settings, at once); both sticks only recentre
    g_big_screen = g_view_choice == 2;
    // 3D needs the game's camera, seen in the last frames
    const glx::Camera cam = glx::camera();
    learn_world_up();
    if (cam.valid && cam.frame != g_last_cam_frame) {
        g_last_cam_frame = cam.frame;
        g_frames_since_camera = 0;
        learn_projection_y(cam);
    } else if (g_frames_since_camera < 100000) {
        g_frames_since_camera++;
    }
    // The game's cutscenes. 0.6.2 (option "cutscenes" 0, the default): around him in 3D, the game's own cutscene camera
    // seen in stereo with the head free (plan_cutscene), never from his head; from where he faces as it begins, black a
    // moment in and out (no frame of the chase camera between), no recentre at its end (first person begins the way the
    // game's camera looks). Option 1 (0.6.1's): the game's own picture on a screen fixed in the room, back to play
    // recentred. The big screen view keeps everything on the big screen.
    const CutsceneRead cine_read = engine_camera_cutscene();
    if (!g_cutscene.on()) {
        g_cine_fell_back = false;  // (each one tries 3D again)
        g_cine_wait_since = -1;
    }
    const bool around_wanted = g_settings.cutscenes == 0 && !g_big_screen;
    const CutsceneView cine = g_cutscene.update(cine_read, now, around_wanted && !g_cine_fell_back);
    if (cine_read.action_shot) g_action_shot_frames++;
    // around him needs the eyes' exact matrices (the game's projection's y, learned from its first frames: the intro
    // plays straight after the loading, 0.6.1's log 7): black until then, the screen if it takes longer than kCineWait
    bool cine_wait = false;
    if (cine.around && !(g_up_known && g_projy_known)) {
        if (g_cine_wait_since < 0) {
            g_cine_wait_since = now;
            LOGI("vr: the cutscene waits for the game's projection (black) before it is shown around him");
        }
        if (now - g_cine_wait_since > kCineWait) {
            g_cine_fell_back = true;
            LOGW("vr: the game's projection is still not known after %.1f s: this cutscene goes on the screen", kCineWait);
        }
        cine_wait = true;
    }
    if (cine.entered) {
        g_cutscenes++;
        g_cutscene_placed = false;
        g_cine_origin_set = false;
        g_cine_cuts = 0;
        g_cine_last_valid = false;
        g_cine_this_3d = cine.around;
        if (cine.around) g_cine_3d_count++;
        else g_cine_screen_count++;
        g_blink = 1.0f + dt / 0.12f;  // (black on this frame, then the snap turn's fade)
        LOGI("vr: a cutscene begins (%s): %s", g_settings.cutscenes == 0 ? "option: around you in 3D" : "option: on a screen",
             cine.around ? "around him in 3D, the game's own camera in stereo, the head free"
                         : "on the screen fixed in the room, before where he faces now");
    } else if (cine.screen && g_cine_this_3d) {
        g_cine_this_3d = false;  // (the option changed, or it fell back)
        g_cine_screen_count++;
        LOGI("vr: the cutscene goes on the screen fixed in the room (%s)",
             g_cine_fell_back ? "the eyes' matrices never came" : "the option changed");
    } else if (cine.around && !g_cine_this_3d) {
        g_cine_this_3d = true;
        g_cine_origin_set = false;
        g_cine_3d_count++;
        LOGI("vr: the cutscene goes around him in 3D (the option changed)");
    }
    if (cine.left) {
        g_cutscene_seconds += cine.seconds;
        LOGI("vr: the cutscene is over (%.1f s %s, %ld camera cuts): play again", cine.seconds,
             g_cine_this_3d ? "around him in 3D" : "on the screen", g_cine_cuts);
        if (!g_cine_this_3d && fi.views_valid) recentre(fi.head);  // (the screen's way: play from where he faces)
        g_blink = 1.0f + dt / 0.12f;  // (black on this frame, then the snap turn's fade)
        g_cine_this_3d = false;
    }
    if (cine.around && (cine.gap || cine_wait)) g_blink = 1.0f + dt / 0.12f;  // black: not yet, or its end
    const bool three_d = !g_big_screen && !cine.screen && !cine_wait && !menus && cam.valid &&
                         g_frames_since_camera < 30 && !glx::stereo_disabled() && fi.views_valid;
    g_cine_3d = three_d && cine.around;
    const bool play_3d = three_d && !g_cine_3d;  // 3D play (not a cutscene around him: no gestures, jump, touch)
    if (g_cine_3d) {
        g_cine_frames++;
        g_menu.hint("hint_cine_3d", "A cutscene, all around you: look anywhere. To skip it, point at Skip and pull the "
                    "trigger.", now);
    }
    // 0.6.1 (the UI audit): each change of what the picture is, so the next log tells which of the game's screens (the
    // pause phone, the map, the shop, a tutorial, a result) come as the phone/big screen and which in 3D play
    {
        static int s_mode = -1;
        const int mode = g_cine_3d ? 5 : three_d ? 0 : cine.screen ? 1 : cine_wait ? 6 : g_big_screen ? 2 : menus ? 3 : 4;
        if (mode != s_mode) {
            static long s_changes = 0;
            if (++s_changes <= 400) {
                LOGI("vr: the picture is now %s (%.2f s; the game's play flag %s, its camera %s)",
                     mode == 0 ? "3D play" : mode == 1 ? "the cutscene screen" : mode == 2 ? "the big screen"
                     : mode == 3 ? "the game's menus (the phone)" : mode == 5 ? "a cutscene around him in 3D"
                     : mode == 6 ? "black (a cutscene waiting for the game's projection)"
                     : "2D (no camera from the game yet)",
                     now, menus ? "off" : "on", cam.valid && g_frames_since_camera < 30 ? "fresh" : "stale");
            }
            s_mode = mode;
        }
    }
    if (three_d && g_first_3d_at < 0) {
        g_first_3d_at = now;
        LOGI("vr: the first 3D frame (frame %ld, after %ld game steps that took %.1f s in all: the loading; 0.5.1 on the "
             "recompiled engine took about 2.5 s for its first step)", g_frames, g_game_steps, g_steps_ms_total / 1000.0);
    }
    const bool want_fp = g_view_choice == 0 ? g_settings.camera == 1 : (g_view_choice == 1 && g_settings.camera == 0);
    g_first_person =
        play_3d && want_fp && !player_head_lost() && g_up_known && g_projy_known && g_yaw_sign_known;
    if (want_fp && player_head_lost() && !g_fp_told_lost && play_3d) {
        g_fp_told_lost = true;
        g_menu.note("First person is off: Spider-Man's head was not found. Third person instead.", 6.0, now);
    }
    if (!g_first_person) {
        g_own_yaw_set = false;
    }
    // 0.6.4: Physics swinging where there are hands a web leaves: first person chosen and his head found (a menu or a
    // cutscene does not change it); third person swings the game's own way
    g_physics_on = g_settings.swing_style == 0 && want_fp && !player_head_lost() && g_up_known && g_projy_known &&
                   g_yaw_sign_known;
    g_motion.set_swing_style(g_physics_on ? 0 : 1);
    // Hints come with what they teach (0.5.0; 0.4.0 showed them all on the first frame of play): getting about when
    // the player first moves on their own, fighting when the first fight starts (below, with the hit hooks), the
    // options after a minute and a half of play.
    static double s_moving_for = 0, s_play_for = 0;
    if (play_3d) g_played = true;  // (0.6.2: not a cutscene around him: the intro plays before any play)
    g_menu.quiet(play_3d && (in_combat(now) || player_fighting()));  // 0.6.3: no note ever comes up in a fight
    if (play_3d) {
        s_play_for += fi.frame_seconds;
        const float stick = std::max(std::fabs(fi.controls.left_x), std::fabs(fi.controls.left_y));
        if (stick > 0.4f || fi.controls.left_trigger > 0.5f || fi.controls.right_trigger > 0.5f) {
            s_moving_for += fi.frame_seconds;
        }
        if (s_moving_for > 1.0 && g_physics_on) {
            g_menu.hint("hint_travel_064", "Pull a trigger with that hand open to shoot a web. Once it holds, pull that hand "
                        "toward you to swing on it. A jumps.", now);
        } else if (s_moving_for > 1.0) {
            g_menu.hint("hint_travel", "Swing: hold a trigger with that hand open (the web comes from it) and point the "
                        "hand the way to go. Tap a trigger to jump.", now);
        }
        if (s_play_for > 90.0) {
            g_menu.hint("hint_options_play", "Hold the Menu button for the VR options; tap it to pause the game.", now);
        }
        // 0.6.0: the hands' controls from the start of play (the owner's 0.5.2 test: "no VR motion controls"), not only
        // once a fight begins; a new key, so it shows on an install that saw the old hints
        if (g_first_person && g_settings.gestures && s_play_for > 8.0) {
            g_menu.hint("hint_hands_063", "Your hands are his. Grip is always a fist: just punch, at who you want to hit. "
                        "In a fight, pull a trigger with that hand open to web who you point at.", now);
        }
    }
    if (g_first_person) {
        g_menu.hint("hint_fp", "First person: the right stick turns. Click both sticks to recentre; the view is in the menu.", now);
    }
    if (!three_d && menus && !g_played) {
        g_menu.hint("hint_pointer", "Point and pull the trigger to tap. B goes back.", now);
        g_menu.hint("hint_options", "Hold the Menu button for the VR options (the launcher's, here in the headset). A tap "
                    "of Menu is the game's own pause.", now);
    }
    g_was_3d = three_d;
    // 0.6.2: the phone only when taken from behind the hip (phone_frame); every other menu in play before him
    phone_frame(env, fi, play_3d, menus, now);  // (never in a cutscene around him)
    if (now < g_b_until) fi.controls.b = true;  // (closing the game's menu as the phone is put away)
    const int phone_hand = g_phone_hand;
    const int poke_hand = 1 - phone_hand;
    const bool phone = g_phone_held && g_phone_state == kPhoneGame && menus && !g_big_screen && fi.views_valid &&
                       fi.hand_valid[phone_hand];
    // 0.6.4: the phone itself, drawn in each eye in his hand: while he plays on, and under the game's menu on its glass
    const bool phone_body = g_phone_held && g_phone_gl.usable() && fi.views_valid && fi.hand_valid[phone_hand];
    const bool phone_live = phone_body && play_3d && !menus;
    const PhoneSpec phone_spec_here = phone_spec_now();
    const Pose phone_at = phone_body ? phone_hold_pose(fi.hand_grip[phone_hand], phone_hand == 0, phone_spec_here) : Pose{};
    const Pose phone_glass = phone_glass_pose(phone_at, phone_spec_here);
    const bool play_menu = menus && g_played && !g_big_screen && !phone && fi.views_valid;
    if (!play_menu) g_menu_placed = false;
    if (!phone && g_phone_drag) {
        touch_release(env);
        g_phone_drag = false;
    }
    if (phone_live && g_phone_state == kPhoneLocked) {
        g_menu.hint("hint_phone_064", "Your phone: raise it and look at it, or tap it. Tap its apps with your other hand's "
                    "finger. Let go of the grip to put it away.", now);
    }
    if (play_3d && g_settings.phone_menus) {
        static double s_play_since = -1;
        if (s_play_since < 0) s_play_since = now;
        if (now - s_play_since > 60) {
            g_menu.hint("hint_phone_take_064", "Your phone is behind your hip: reach back and hold the grip to take it out. "
                        "The game's menu, your music and more are on it.", now);
        }
    }
    // the controllers to the game
    mark("vr: the controllers to the game");
    announce(env);
    const bool cine_screen = cine.screen && !phone && fi.views_valid;
    // (0.6.4: the game's menu on the phone's glass, its own layer there: sharp; the flat 0.6.3 picture in the hand only if
    // the phone's drawing failed)
    const Pose screen = phone ? (phone_body ? phone_glass : phone_pose(fi, phone_hand))
                        : cine_screen ? cutscene_pose(fi.head)
                        : play_menu && !cine.screen ? menu_pose(fi.head, now, dt)
                        : screen_pose();
    const float screen_w = phone ? (phone_body ? phone_spec_here.screen_w : g_settings.phone_width) : g_settings.screen_width;
    const float screen_h = cutscene_screen_height(screen_w, glx::game_width(), glx::game_height(),
                                                  cine_screen && kCutsceneWide);
    quest::PointerLayers layers;
    bool pointer_trigger = false;
    MotionEvents mev;
    float cam_y = 0;
    const bool cam_y_known = game_yaw(cam, cam_y);
    if (g_first_person && !g_own_yaw_set && cam_y_known) {
        // first person begins looking the way the game's camera did (the view's yaw is own yaw + the head's from the
        // anchor)
        g_motion.set_own_yaw(quest::wrap_angle(
            cam_y - quest::wrap_angle(quest::tracking_yaw(fi.head.orientation) - g_anchor_yaw)));
        g_own_yaw_set = true;
    }
    for (int h = 0; h < 2; h++) g_floor[h][3] = Floor{};  // (the Spider-Sense's buzz: set again below while it lasts)
    if (fi.focused && g_opts_shown) {
        options_frame(env, fi, now, layers);  // the game gets nothing (release_all as they opened)
        set_swing_anchor(false, nullptr);
        swing_drive_set(DriveAsk{});
    } else if (fi.focused) {
        if (!three_d && !cine_wait && fi.views_valid) {
            g_pointer_lock = phone ? poke_hand : -1;
            const bool poking = phone && poke(env, fi, poke_hand, screen, screen_w, screen_h, layers);
            if (phone && !poking) phone_stick(env, fi, dt);
            if (!poking) {
                pointer_trigger = pointer(env, fi, screen, screen_w, screen_h, layers);
            } else {
                pointer_trigger = true;
            }
        } else if (three_d && fi.views_valid && (engine_camera_play_held() || g_cine_3d) && g_hud_last_valid &&
                   g_hud_last_w > 0 && g_hud_last_h > 0) {
            // 0.6.2: and through a cutscene around him: its Skip and the game's taps on the HUD panel
            // 0.6.1 (session 19): the game holds its play for a pop-up of its HUD (a tutorial's card, a prompt, a
            // confirm box) and waits for a tap: the pointer works on the HUD panel then (the game stands still, so its
            // trigger is no jump or web). 0.6.0 had no pointer in play: such a card could not be tapped.
            g_pointer_lock = -1;
            pointer_trigger = pointer(env, fi, g_hud_last, g_hud_last_w, g_hud_last_h, layers);
            g_poke_down = false;
            static long s_hud_taps_logged = 0;
            if (pointer_trigger && g_on_screen && s_hud_taps_logged < 20) {
                s_hud_taps_logged++;
                LOGI("vr: a tap on the HUD %s (the pointer on its panel)",
                     g_cine_3d ? "in a cutscene around him" : "while the game holds its play");
            }
        } else {
            touch_release(env);
            g_poke_down = false;
        }
        if (phone_live && g_phone_state != kPhoneGame) {
            phone_screen_frame(env, fi, phone_spec_here, phone_glass, now, layers);
        }
        // 0.6.4: what the phone keeps from the game
        quest::FrameInfo fi_play;
        const quest::FrameInfo* fg = &fi;
        if (!menus && (g_phone_held || g_phone_linger)) {
            fi_play = fi;
            phone_mute(fi_play.controls);
            fg = &fi_play;
        }
        MotionInput in;
        in.fi = fg;
        in.now = now;
        in.dt = dt;
        in.play = play_3d;  // (0.6.2: a cutscene around him takes the pad as the 0.6.1 screen did: no gestures, A jump)
        {
            // the real time between the hands' poses (a frame missed makes it longer than the display's period)
            static long long s_pose_at = 0;
            const long long at = static_cast<long long>(fi.display_time);
            const double gap = s_pose_at != 0 ? static_cast<double>(at - s_pose_at) * 1e-9 : 0.0;
            in.pose_dt = gap > 1e-3 && gap < 0.25 ? static_cast<float>(gap) : dt;
            s_pose_at = at;
        }
        in.swinging = play_3d && g_body_state == kMoveSwinging;
        in.on_wall = play_3d && g_body_state == kMoveWall;
        in.menus = menus;
        in.pointer_trigger = pointer_trigger || ((!three_d || g_cine_3d) && g_on_screen);
        in.chord = qa.chord_held;
        in.combat = in_combat(now);
        in.anchor_yaw = g_anchor_yaw;
        in.camera_yaw_known = cam_y_known;
        in.camera_yaw = cam_y;
        in.own_turn = g_first_person;
        in.move_by_head = g_first_person && g_settings.move_by_head;
        in.own_minus_camera = g_first_person && cam_y_known ? quest::wrap_angle(g_motion.own_yaw() - cam_y) : 0.0f;
        // 0.6.1: in the air (the body's state: the game's own machine once the body merge reads it), and the game's own
        // A prompts on its HUD (a finisher, a quick-time event, interact)
        in.in_air = play_3d && (g_body_state == kMoveAir || g_body_state == kMoveSwinging);
        // 0.6.2: the game's own combat states (0x27..0x35: report_controls; the owner's 0.6.1 fight logged types 39, 45,
        // 46): the triggers are his fists then, never the jump or the swing
        {
            in.fighting = play_3d && player_fighting();
            g_ctl.fight_frames += in.fighting ? 1 : 0;
        }
        if (play_3d) {
            bool fin = false;
            in.a_prompt = hud_a_prompt(fin);
            in.finisher_prompt = fin;
        }
        for (int h = 0; h < 2; h++) {  // 0.6.4 Physics: the webs as the last frame left them
            const PhysWeb& p = g_phys[h];
            in.web_held[h] = p.rope.state == RopeState::kHeld;
            in.web_cut[h] = p.cut;
            in.web_down[h] = p.stood;
            g_phys[h].stood = false;
            if (p.by_grip && p.rope.state == RopeState::kSwinging) in.web_grip_hand = h;
            if (p.rope.holding() && fi.hand_valid[h]) in.web_dir[h] = normalize(p.rope.end() - fi.hand_grip[h].position);
        }
        mev = gamepad(env, *fg, in);
        // the phone opened the VR menu this very frame: what gamepad() has just sent must not stay pushed under it
        if (g_opts_shown) release_all(env);
        // 0.6.1: the web of the trigger that holds the swing leaves that hand (game_events.h set_swing_hand)
        set_swing_hand(mev.swing_hand);
        // 0.6.1 the web pull (the owner: "pull myself off the ground with a web"): a trigger pulled with the hand open
        // (no fist: a punch is no pull) and that hand yanked DOWN within 0.6 s, 15 cm or more at 1.5 m/s or more, gives
        // the game's own StraightUp move for 0.8 s (game_events.h set_web_pull): the held trigger's jump and swing
        // become the pull up out of it.
        {
            static double s_trig_at[2] = {-10, -10}, s_pull_until = 0, s_last_t = 0;
            static float s_trig_y[2] = {}, s_last_y[2] = {};
            static bool s_was[2] = {};
            const float trig[2] = {fg->controls.left_trigger, fg->controls.right_trigger};
            const float grip[2] = {fg->controls.left_grip, fg->controls.right_grip};
            const double gap = now - s_last_t;
            for (int h = 0; h < 2; h++) {
                const bool down = trig[h] > 0.55f && (grip[h] < 0.5f || s_was[h]) && fi.hand_valid[h];
                const float y = fi.hand_grip[h].position.y;
                if (down && !s_was[h]) {
                    s_trig_at[h] = now;
                    s_trig_y[h] = y;
                }
                // (0.6.4: not with Physics: there a yank on a web that holds is the web zip, phys_web_hands)
                if (down && s_was[h] && play_3d && now - s_trig_at[h] < 0.6 && gap > 1e-4 && gap < 0.1 && !g_physics_on) {
                    const float speed = static_cast<float>((s_last_y[h] - y) / gap);
                    if (s_trig_y[h] - y > 0.15f && speed > 1.5f) {
                        s_pull_until = now + 0.8;
                        g_web_pull_hand = h;
                        g_web_pull_until = s_pull_until;
                        s_trig_at[h] = -10;
                        g_ctl.pull_gestures++;
                        LOGI("vr: a web pull (the %s hand yanked down %.0f cm at %.1f m/s, its trigger held)",
                             h == 0 ? "left" : "right", (s_trig_y[h] - y) * 100.0f, speed);
                    }
                }
                s_was[h] = down;
                s_last_y[h] = y;
            }
            s_last_t = now;
            set_web_pull(play_3d ? s_pull_until : 0.0, now);
        }
        if (mev.flip != 0) flip_begin(mev.flip, now);
        // 0.6.4 the Spider-Sense (option spidey_sense, off by default): an open hand held at the temple
        {
            const SpideyFrame sf = spidey_sense_frame(*fg, g_settings.spidey_sense, g_settings.spidey_sense_cooldown,
                                                      play_3d && !g_phone_held && !g_opts_shown, now);
            for (int h = 0; h < 2; h++) g_floor[h][3] = Floor{sf.amp[h], kFeelCombat};
            if (sf.silent && sf.started) port_sound(env, "spidey_sense", 0.9f);
            if (sf.hint) {
                g_menu.hint("hint_sense_064", "Spider-Sense: hold an open hand still at your temple for a moment and "
                            "everything slows down.", now);
            }
        }
        phys_webs_pulled(mev, play_3d, now);  // 0.6.4: what bears him from this step on, what is let go
        g_ctl.a_jumps += mev.a_jumped && !g_ctl.a_was ? 1 : 0;
        g_ctl.a_was = mev.a_jumped;
        g_ctl.finisher_punches += mev.finisher_by_punch ? 1 : 0;
        g_ctl.a_prompt_frames += in.a_prompt ? 1 : 0;
        g_ctl.finisher_frames += in.finisher_prompt ? 1 : 0;
        g_ctl.air_frames += in.in_air ? 1 : 0;
        // 0.5.3: what the body did, for the 10 s log
        for (int h = 0; h < 2; h++) {
            g_gest.punches += mev.punched[h] ? 1 : 0;
            if (mev.punched[h] && std::isfinite(mev.punch_peak[h])) {
                const double pk = mev.punch_peak[h];
                g_gest.peak_least = g_gest.peak_sum == 0 ? pk : std::min(g_gest.peak_least, pk);
                g_gest.peak_sum += pk;
                g_gest.peak_most = std::max(g_gest.peak_most, pk);
            }
            g_gest.thwips += mev.thwipped[h] ? 1 : 0;
            g_gest.counters += mev.countered[h] ? 1 : 0;
        }
        g_gest.dodges += mev.dodged ? 1 : 0;
        g_gest.swings += mev.swing_started ? 1 : 0;
        g_body_swinging = mev.swing_hand >= 0;
        if (play_3d) {
            g_gest.frames++;
            for (int h = 0; h < 2; h++) g_gest.fist_frames += g_motion.fist(h) ? 1 : 0;
        }
    } else {
        release_all(env);
        g_poke_down = false;
        set_swing_anchor(false, nullptr);
        swing_drive_set(DriveAsk{});
    }
    mark("vr: the eyes' matrices");
    // the eyes' matrices: from the last frame's camera now, from this frame's as soon as its draws show it
    Mat4 corr[2] = {Mat4::identity(), Mat4::identity()};
    g_frame_3d = three_d;
    // 0.6.0: a palm pressed flat on a wall may bend his fingers back a little past straight (curl 0 is straight since
    // the IK's table hand; skin_ik takes curls down to -0.2: about 7, 9.5 and 7 degrees a joint at -0.1)
    g_overlay.set_back_bend(-0.1f);
    step_hand_poses(fi, mev, play_3d, now, dt);
    for (int h = 0; h < 2; h++) {
        g_frame_hand[h] = hand_input(fi, h);
        if (play_3d && g_settings.hand_touch) g_overlay.touch_adjust(h, g_frame_hand[h]);
        // a fist stays a fist against a wall, a web hand keeps its web (the hand itself still stops there)
        if (g_motion.fist(h) || g_hand_pose[h].web != WebHand::kNone) {
            std::copy(g_hand_pose[h].curl, g_hand_pose[h].curl + 5, g_frame_hand[h].curl);
        }
    }
    g_frame_hands_valid = true;
    if (three_d) {
        for (int e = 0; e < 2; e++) {
            g_frame_rel[e] = relative_to_anchor(fi.eye[e]);
            std::copy(fi.fov[e], fi.fov[e] + 4, g_frame_fov[e]);
        }
        step_chest(fi, dt);  // 0.6.1: the player's chest (his body turns toward it), before the plan and the IK's targets
        // the HUD's place this frame, before the plan (the markers on it) and the panel (shown there)
        g_hud_last = hud_pose(fi.head, fi.frame_seconds, in_combat(now));
        g_hud_last_w = g_settings.hud_width;
        g_hud_last_h = g_settings.hud_width * static_cast<float>(glx::game_height()) /
                       static_cast<float>(std::max(1, glx::game_width()));
        g_hud_last_valid = true;
        minimap_frame(fi, now);  // 0.6.1 the minimap: the objective, the HUD disc's fade, the wrist's glance
        flip_frame(now, g_body_state == kMoveAir || g_body_state == kMoveSwinging);
        if (g_cine_3d) plan_cutscene();  // 0.6.2: the engine's camera hung at the cutscene's
        else plan_camera(g_first_person && g_own_yaw_set);
        plan_aim(mev, g_first_person && g_own_yaw_set);
        corr_from_camera(cam, corr);
    } else {
        engine_camera_plan(CamPlan{}, g_frames);  // the hook leaves the camera as the game has it (its frame current)
        combat_aim(nullptr, g_frames);
        g_chest.reset();  // the chest begins again at the head's yaw
        g_chest_valid = false;
        glx::set_fade(false, 0, 0);
        glx::skin::set_targets(glx::skin::Targets{});
        g_last_targets = glx::skin::Targets{};
    }
    // the scene's depth: both eyes' for smoother motion (decided on the last frame's time), the left eye's for the hands
    // (0.6.4: not with the phone out: it is drawn after the game's depth, and would be moved as the world behind it)
    g_warp_on = three_d && !phone_live && g_settings.eye_test == 0 && g_headset->makes_frames() &&
                g_warp.wanted(g_settings.space_warp, three_d, now, g_headset->last_work_seconds(),
                              g_headset->display_refresh() > 1.0f ? 1.0 / g_headset->display_refresh() : 1.0 / 72.0);
    {
        WebLine line;  // (0.6.3: a web out: hidden behind what is nearer in each eye)
        const bool web = play_3d && (engine_camera_web_line(0, line) || engine_camera_web_line(1, line) ||
                                     g_phys[0].rope.state != RopeState::kNone || g_phys[1].rope.state != RopeState::kNone);
        glx::set_want_depth(!three_d ? 0 : g_warp_on || web || phone_live ? 2 : g_settings.hand_touch && play_3d ? 1 : 0);
    }
    glx::set_share_passes(g_settings.shared_shadows);
    if (three_d) update_foveation(fi, now);
    crash::set_phase("gl: the frame's start (the eyes' targets)");
    glx::begin_frame(three_d ? glx::Mode::kStereo : glx::Mode::kFlat, corr[0], corr[1]);
    const double t_step0 = now_seconds();
    game_step(env, cls);
    const double t_step1 = now_seconds();
    g_t_step += (t_step1 - t_step0) * 1000.0;
    g_t_frames++;
    // 0.6.2 a cutscene around him: its camera this step (the hook kept the game's own): a jump of its place or forward is
    // a camera cut. The view went with it in this same frame (the hook maps with this step's camera); for smoother
    // motion it is a cut (a new anchor serial: no frame made across it). Counted for the log.
    if (g_cine_3d) {
        if (g_frame_owned) g_cine_owned++;
        const GameCam gc = engine_camera_game();
        float fwd[3] = {}, len = 0;
        for (int i = 0; i < 3; i++) {
            fwd[i] = gc.target[i] - gc.pos[i];
            len += fwd[i] * fwd[i];
        }
        len = std::sqrt(len);
        if (gc.valid && gc.frame == g_frames && len > 1e-6f && std::isfinite(len)) {
            for (float& v : fwd) v /= len;
            if (g_cine_last_valid) {
                float moved = 0, c = 0;
                for (int i = 0; i < 3; i++) {
                    moved += (gc.pos[i] - g_cine_last_pos[i]) * (gc.pos[i] - g_cine_last_pos[i]);
                    c += fwd[i] * g_cine_last_fwd[i];
                }
                moved = std::sqrt(moved) / std::max(1e-3f, g_settings.world_scale);
                if (moved > kCineCutMetres || c < kCineCutCos) {
                    g_cine_cuts++;
                    g_cine_cuts_all++;
                    g_anchor_serial++;
                    TVR_LOG_LIMITED(60, kInfo, "vr: the cutscene's camera cut (%.1f m, %.0f deg in a frame; %ld in this one): "
                                               "the view goes with it", moved,
                                    std::acos(std::clamp(c, -1.0f, 1.0f)) * 57.29578f, g_cine_cuts);
                }
            }
            std::copy(gc.pos, gc.pos + 3, g_cine_last_pos);
            std::copy(fwd, fwd + 3, g_cine_last_fwd);
            g_cine_last_valid = true;
        }
        static bool s_told = false;
        if (!s_told && g_frame_owned) {
            s_told = true;
            const CamStats cs = engine_camera_stats();
            LOGI("vr: a cutscene around him: the engine's camera at the cutscene's (its field of view %.0f deg high; the "
                 "eyes' with the margin drawn), %s", cs.cine_fovy_deg,
                 g_settings.level_horizon ? "its yaw only (the horizon level: the head pitches and rolls)"
                                          : "its whole turn (Keep the horizon level off)");
        }
    } else {
        g_cine_last_valid = false;
    }
    {
        // the log: which way he moves for the stick pushed forward, against the view's own yaw and the game camera's
        const OwnedView ov = engine_camera_owned();
        if (g_frame_owned && ov.valid && ov.frame == g_frames && !ov.at_game_camera) {
            const int e1 = (g_up_axis + 1) % 3, e2 = (g_up_axis + 2) % 3;
            if (g_move_last_valid) {
                const float dx = ov.player[e1] - g_move_last[e1], dy = ov.player[e2] - g_move_last[e2];
                const float speed = std::sqrt(dx * dx + dy * dy) / g_settings.world_scale /
                                    static_cast<float>(std::max(fi.frame_seconds, 1e-3));
                float gy = 0;
                if (speed > 2.0f && speed < 40.0f && fi.controls.left_y > 0.8f && std::fabs(fi.controls.left_x) < 0.3f &&
                    game_yaw(cam, gy)) {
                    const float move = g_yaw_sign * std::atan2(dy, dx);
                    g_move_err_own += std::fabs(quest::wrap_angle(move - g_motion.own_yaw()));
                    g_move_err_game += std::fabs(quest::wrap_angle(move - gy));
                    g_move_samples++;
                }
            }
            std::copy(ov.player, ov.player + 3, g_move_last);
            g_move_last_valid = true;
        } else {
            g_move_last_valid = false;
        }
    }
    // 0.6.0 the city's people: the pedestrians as this step left them (the game's thread, between its steps)
    crash::set_phase("vr: the city's people");
    const CivilianEvents cev = civilians_frame(civ_input(now));
    crash::set_phase("gl: the frame's end (the right eye's replay)");
    const glx::FrameResult res = glx::end_frame();
    g_t_end += (now_seconds() - t_step1) * 1000.0;
    crash::set_phase("vr: haptics and comfort");
    if (res.replayed && res.replay_errors > 0) {
        if (++g_replay_error_frames >= 90) {
            glx::disable_stereo("the right eye's replay keeps making GL errors");
            g_menu.note("3D is off: the game shows on the big screen", 5.0, now);
        }
    } else if (res.replayed) {
        g_replay_error_frames = 0;
    }
    // what is felt (clips as Arkham Shadow's: a hold, then a fade)
    const GameEvents ev = take_game_events();
    if (mev.swing_hand >= 0) g_last_swing_hand = mev.swing_hand;
    {
        g_gc.given += ev.hits_given;
        g_gc.taken += ev.hits_taken;
        g_gc.sense += ev.spider_sense;
        g_gc.landings += ev.landings;
        g_gc.swing_webs += ev.swing_webs;
        g_gc.shots[0] += ev.shots[0];
        g_gc.shots[1] += ev.shots[1];
        g_gc.heavy += ev.heavy_punches;
        g_gc.counters += ev.counters;
        g_gc.steps += ev.steps;
        if (ev.aimed_id >= 0 && ev.aimed_hand >= 0 && ev.aimed_hand < 2) g_gc.aimed[ev.aimed_hand]++;
        if (ev.hits_given > 0 && g_gc_strike_at >= 0 && now - g_gc_strike_at <= 1.0) {
            const double ms = (now - g_gc_strike_at) * 1000.0;
            g_gc.strikes_landed++;
            g_gc.land_ms_sum += ms;
            g_gc.land_ms_most = std::max(g_gc.land_ms_most, ms);
            g_gc_strike_at = -1;
        }
        if (mev.punched[0] || mev.punched[1] || mev.thwipped[0] || mev.thwipped[1]) {
            g_gc.strikes++;
            g_gc_strike_at = now;
        }
    }
    // his animation events (game_events.cpp 0x2f1f38): felt as they happen in the animation
    // the hand that last thwipped, and when (0.6.1: the game's web shot a moment later is felt in it)
    static int s_thwip_hand = -1;
    static double s_thwip_at = -100;
    for (int h = 0; h < 2; h++) {
        if (mev.thwipped[h]) s_thwip_hand = h, s_thwip_at = now;
    }
    if (play_3d) {
        if (ev.landings > 0) {  // his feet meet the ground: 0.6.1 a hop a tap, a long fall's end a hard shake
            const float fell = now - g_fall_at < 0.5 ? g_fall.peak : -1.0f;
            const Feel3 lf = landing_feel(fell);
            clip(0, now, lf.amp, lf.hold, lf.fade, kFeelSwing);
            clip(1, now, lf.amp, lf.hold, lf.fade, kFeelSwing);
            g_landings_felt++;
            g_landing_fell_most = std::max(g_landing_fell_most, fell);
        }
        if (ev.swing_webs > 0) {  // the swing's web leaves his hand: the hand that holds the swing
            const int h = mev.swing_hand >= 0 ? mev.swing_hand : g_last_swing_hand;
            if (h >= 0) clip(h, now, 0.7f, 0.04f, 0.06f, kFeelSwing);
        }
        // the web shot leaves his hand: felt in the hand the player thwipped with (within 0.6 s), else the player's hand
        // that is his shooting one (the world's mirror swaps them)
        const bool mirrored = g_up_sign * g_yaw_sign < 0;
        for (int k = 0; k < 2; k++) {
            if (ev.shots[k] <= 0) continue;
            const int h = s_thwip_hand >= 0 && now - s_thwip_at < 0.6 ? s_thwip_hand : mirrored ? 1 - k : k;
            clip(h, now, 0.5f, 0.03f, 0.05f);
        }
        if (ev.heavy_punches > 0 && g_strike_hand >= 0 && now - g_strike_time < 1.5)
            clip(g_strike_hand, now, 1.0f, 0.10f, 0.20f);  // a finisher's heavy blow
        if (ev.counters > 0) {  // his counter begins
            clip(0, now, 0.6f, 0.05f, 0.10f);
            clip(1, now, 0.6f, 0.05f, 0.10f);
        }
        if (ev.steps > 0 && g_settings.haptic_swing) {  // a footstep: barely there (off with traversal haptics)
            clip(0, now, 0.08f, 0.01f, 0.02f, kFeelSwing);
            clip(1, now, 0.08f, 0.01f, 0.02f, kFeelSwing);
        }
    }
    static float s_strike_peak = 0;
    for (int h = 0; h < 2; h++) {
        if (mev.punched[h] || mev.thwipped[h]) {
            g_strike_hand = h;
            g_strike_time = now;
            s_strike_peak = mev.punched[h] ? mev.punch_peak[h] : 0.0f;
        }
    }
    // a fight: from a blow given or taken, or the spider-sense warning, for 8 s after the last
    if (ev.hits_given > 0 || ev.hits_taken > 0 || ev.spider_sense > 0) {
        g_combat_until = now + 8.0;
    }
    // (each at most so often: a hook the game calls many times for one blow, or every frame in a hazard, is one
    // clip, not a buzz)
    static double s_given_at = -1, s_taken_at = -1;
    if (ev.hits_given > 0 && now - s_given_at > 0.09) {
        if (s_given_at < 0) LOGI("vr: a blow of his landed (the hit hook works)");
        s_given_at = now;
        // the blow landing (game_events: his attack hit something): in the hand that struck it, a moment after the
        // throw; a hard punch (3.2 m/s or more) harder and longer; a blow from the buttons alone in both hands
        if (g_strike_hand >= 0 && now - g_strike_time < 0.8) {
            if (s_strike_peak >= 3.2f) clip(g_strike_hand, now, 1.0f, 0.14f, 0.22f);
            else clip(g_strike_hand, now, 0.85f, 0.09f, 0.10f);
        } else {
            clip(0, now, 0.6f, 0.06f, 0.08f);
            clip(1, now, 0.6f, 0.06f, 0.08f);
        }
    }
    // the spider-sense: a light tingle in both hands as the game flashes it (a blow is coming: counter now)
    static double s_sense_at = -1;
    if (ev.spider_sense > 0 && now - s_sense_at > 0.25) {
        if (s_sense_at < 0) LOGI("vr: spider-sense (the spider-sense hook works)");
        s_sense_at = now;
        clip(0, now, 0.55f, 0.04f, 0.18f);
        clip(1, now, 0.55f, 0.04f, 0.18f);
    }
    if (ev.hits_taken > 0 && now - s_taken_at > 0.30) {
        if (s_taken_at < 0) LOGI("vr: Spider-Man took a blow (the hurt hook works)");
        s_taken_at = now;
        clip(0, now, 1.0f, 0.16f, 0.22f);
        clip(1, now, 1.0f, 0.16f, 0.22f);
    }
    for (int h = 0; h < 2; h++) {
        if (mev.punched[h]) clip(h, now, 0.45f, 0.03f, 0.04f);    // the fist stopping (the throw)
        if (mev.thwipped[h]) clip(h, now, 0.4f, 0.02f, 0.04f);    // the web leaving the wrist
        if (mev.countered[h]) clip(h, now, 0.55f, 0.05f, 0.10f);  // the palm's push
    }
    if (mev.dodged) {
        clip(0, now, 0.40f, 0.03f, 0.08f);
        clip(1, now, 0.40f, 0.03f, 0.08f);
    }
    if (play_3d && mev.swing_started && mev.swing_hand >= 0) {
        clip(mev.swing_hand, now, 0.35f, 0.015f, 0.02f, kFeelSwing);  // the shooter pressed
        if (g_physics_on) {
            g_menu.hint("hint_swing_064", "Hold on and let the swing carry you, then let go of the trigger on the way up. Yank a "
                        "web hard to zip to it.", now);
        } else {
            g_menu.hint("hint_swing", "Let go of the trigger to fly off the web. Tap it again to jump.", now);
        }
    }
    phys_webs_frame(fi, mev, play_3d && g_first_person && g_frame_owned && !g_cine_3d, now, dt);  // 0.6.4
    phys_web_hands(fi, play_3d && g_first_person && g_frame_owned && !g_cine_3d, now, dt);
    web_haptics(fi, mev, play_3d, now, dt);
    move_haptics(mev, play_3d, now);
    // 0.6.3: the game's big sounds felt in both hands (sound_feel.h): an explosion, a crash, a heavy blow, in play and in
    // a cutscene alike. Music with a beat wears off (each blow within a few seconds makes the next weaker).
    {
        static double s_last = 0;
        static float s_many = 0;
        const float blow = sound_feel_take();
        s_many *= static_cast<float>(std::exp(-std::clamp(now - s_last, 0.0, 10.0) / 3.0));
        s_last = now;
        const bool scene = !play_3d && !g_opts_shown && !phone && !play_menu && g_played && (cine.screen || g_cine_3d);
        const float least = scene ? 0.22f : 0.40f;
        if ((play_3d || scene) && blow > least) {
            const float wear = 1.0f / (1.0f + 0.5f * std::max(0.0f, s_many - 3.0f));
            const float a = std::min(0.95f, (0.25f + 0.75f * blow) * (scene ? 1.0f : 0.8f)) * wear;
            clip(0, now, a, 0.03f + 0.05f * blow, 0.06f + 0.16f * blow, kFeelSound);
            clip(1, now, a, 0.03f + 0.05f * blow, 0.06f + 0.16f * blow, kFeelSound);
            s_many += 1.0f;
            g_sound_blows++;
        }
    }
    // the city's people: a light tick as a raised hand greets someone, another as he greets back, a firm clap for a
    // high five; the first time people are near, how
    for (int h = 0; h < 2; h++) {
        if (cev.greeted[h]) clip(h, now, 0.22f, 0.02f, 0.04f, kFeelTouch);
        if (cev.answered[h]) clip(h, now, 0.30f, 0.03f, 0.06f, kFeelTouch);
        if (cev.high_five[h]) clip(h, now, 1.0f, 0.06f, 0.14f, kFeelTouch);
    }
    if (cev.nearby > 0 && !in_combat(now)) {
        g_menu.hint("hint_civ", "Raise an open hand to people in front of you and they greet you. When one waves, "
                                "touch their raised hand for a high five.", now);
    }
    // 0.6.1: the touch: the hand pushed into a surface (how far the touch keeps his hand out of it, this frame's
    // touch_adjust) felt steadily, stronger the further it goes in (the owner: "pushing into a wall vibrates harder");
    // eased a little (a push read a frame at a time is not smooth): on in 30 ms, off in 60
    for (int h = 0; h < 2; h++) {
        Floor& f = g_floor[h][0];
        float want = 0;
        if (play_3d && g_settings.hand_touch && g_frame_hands_valid && g_frame_hand[h].valid) {
            const float depth = quest::length(g_overlay.push_of(h));
            want = std::isfinite(depth) ? touch_strength(depth) : 0.0f;
        }
        f.kind = kFeelTouch;
        f.amp += (want - f.amp) * std::min(1.0f, dt / (want > f.amp ? 0.03f : 0.06f));
        if (!(f.amp > 0.005f)) f.amp = 0;
        if (f.amp > 0) {
            g_touch_n[h]++;
            g_touch_sum[h] += f.amp;
            g_touch_most[h] = std::max(g_touch_most[h], f.amp);
        }
    }
    clips_frame(now, fi.frame_seconds);  // last: a blow's clip over the touch and the web's pull in the same hand
    // the comfort: the vignette with the camera's speed and turn, the snap turn's blink
    {
        float target = 0;
        if (three_d && cam.valid) {
            float pos[3];
            for (int i = 0; i < 3; i++) {
                pos[i] = -(cam.view.at(0, i) * cam.view.at(0, 3) + cam.view.at(1, i) * cam.view.at(1, 3) +
                           cam.view.at(2, i) * cam.view.at(2, 3));
            }
            const float yaw = g_first_person ? g_motion.own_yaw() : (cam_y_known ? cam_y : g_cam_last_yaw);
            if (g_cam_motion_valid && g_settings.vignette) {
                float moved = 0;
                for (int i = 0; i < 3; i++) moved += (pos[i] - g_cam_last_pos[i]) * (pos[i] - g_cam_last_pos[i]);
                const float speed = std::sqrt(moved) / g_settings.world_scale / dt;
                const float turn = std::fabs(quest::wrap_angle(yaw - g_cam_last_yaw)) / dt;
                target = std::clamp(std::max((turn - 0.6f) / 1.8f, (speed - 6.0f) / 12.0f), 0.0f, 1.0f) *
                         g_settings.vignette_strength;
            }
            std::copy(pos, pos + 3, g_cam_last_pos);
            g_cam_last_yaw = yaw;
            g_cam_motion_valid = true;
        } else {
            g_cam_motion_valid = false;
        }
        g_vignette += (target - g_vignette) * std::min(1.0f, dt * (target > g_vignette ? 10.0f : 4.0f));
        if (g_settings.snap_blink && (mev.snap_turn || g_motion.turning())) g_blink = 1.0f;
        else g_blink = std::max(0.0f, g_blink - dt / 0.12f);
    }
    // the pictures to the headset
    mark("vr: the pictures to the headset");
    const int gw = glx::game_width(), gh = glx::game_height();
    glDisable(0x8DB9);  // GL_FRAMEBUFFER_SRGB_EXT: the game's picture is sRGB already
    while (glGetError() != GL_NO_ERROR) {
    }
    quest::PanelLayer panel;
    bool eyes = false;
    OverlayFrame ov;
    for (int h = 0; h < 2; h++) ov.hand[h] = hand_input(fi, h);
    {
        // the hands are Spider-Man's own (0.5.0: the port draws none of its own)
        const glx::skin::Status ik = glx::skin::status();
        if (three_d && g_first_person) {
            g_ik_frames++;
            for (int h = 0; h < 2; h++) g_ik_posed_frames[h] += ik.posed[h] ? 1 : 0;
            g_ik_head_hidden += ik.head_hidden ? 1 : 0;
            if (ik.body) {
                g_ik_body_frames++;
                if (std::isfinite(ik.reach)) g_ik_reach = ik.reach;
                for (int h = 0; h < 2; h++) {
                    if (ik.settled[h] && std::isfinite(ik.wrist_bend[h])) {
                        g_ik_bend_n[h]++;
                        g_ik_bend_sum[h] += ik.wrist_bend[h];
                        g_ik_bend_most[h] = std::max(g_ik_bend_most[h], ik.wrist_bend[h]);
                    }
                }
                if (std::isfinite(ik.turned)) g_ik_turned_most = std::max(g_ik_turned_most, std::fabs(ik.turned));
                if (std::isfinite(ik.head_off)) g_ik_head_off_most = std::max(g_ik_head_off_most, ik.head_off);
            }
        }
        // 0.6.1: in the frames each arm is settled on its hand (no ease under way), his drawn wrist and hand's line
        // (skin_ik Status, the player's hand: a mirrored world's swap taken) against the target's
        if (three_d && g_first_person && g_last_targets.on && (ik.settled[0] || ik.settled[1])) {
            const float per_cm = g_last_targets.scale > 1e-3f ? g_last_targets.scale / 100.0f : 1.0f;
            for (int h = 0; h < 2; h++) {
                const glx::skin::Hand& th = g_last_targets.hand[h];
                if (!ik.settled[h] || !th.valid) continue;
                const float* w = ik.wrist[h];
                const float d[3] = {w[0] - th.wrist[0], w[1] - th.wrist[1], w[2] - th.wrist[2]};
                const double cm = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) / per_cm;
                const float* line = ik.line[h];
                const float ll = std::sqrt(line[0] * line[0] + line[1] * line[1] + line[2] * line[2]);
                const float fl = std::sqrt(th.fingers[0] * th.fingers[0] + th.fingers[1] * th.fingers[1] +
                                           th.fingers[2] * th.fingers[2]);
                if (!std::isfinite(cm) || ll < 1e-4f || fl < 1e-4f) continue;
                const float c = (line[0] * th.fingers[0] + line[1] * th.fingers[1] + line[2] * th.fingers[2]) / (ll * fl);
                const double deg = std::acos(std::clamp(c, -1.0f, 1.0f)) * 57.2958;
                g_hand_err_sum[h] += cm;
                g_hand_err_most[h] = std::max(g_hand_err_most[h], cm);
                g_hand_turn_sum[h] += deg;
                g_hand_turn_most[h] = std::max(g_hand_turn_most[h], deg);
                g_hand_err_n[h]++;
            }
        }
        static bool s_told = false;
        if (!s_told && three_d && g_first_person && (ik.posed[0] || ik.posed[1])) {
            s_told = true;
            LOGI("vr: Spider-Man's own arms follow the hands");
        }
    }
    ov.touch = g_settings.hand_touch && play_3d;
    if (ov.touch) ov.body_count = overlay_body(ov.body, kBodyCapsuleMax);
    if (ov.touch) ov.world = overlay_world();
    const bool webs_drawn = three_d && g_first_person && g_frame_owned && !g_cine_3d && g_settings.eye_test != 4;
    web_strands(ov.web, webs_drawn, now);
    if (webs_drawn) phys_web_strands(ov, now, dt);  // 0.6.4: his own webs over the game's lines
    ov.vignette = three_d ? g_vignette : 0.0f;
    ov.blink = three_d ? g_blink : 0.0f;
    if (three_d && (res.drew || !g_drawn_valid)) eyes_drawn_views(fi, cam);  // (0.6.4: before the webs and the touch)
    if (three_d && res.drew) eyes_count(res);
    if (three_d && cam.valid && g_projy_known) {  // (the flip below is not a guess)
        ov.depth.valid = true;
        ov.depth.flip_y = g_proj_y < 0;
        ov.depth.flip_x = -cam.forward * g_proj_y < 0;
        ov.depth.eye = g_drawn_valid ? g_drawn_pose[0] : fi.eye[0];  // (0.6.4: the left picture's own view)
        std::copy(g_drawn_valid ? g_drawn_fov[0] : fi.fov[0], (g_drawn_valid ? g_drawn_fov[0] : fi.fov[0]) + 4,
                  ov.depth.fov);
        ov.depth.p22 = cam.projection.at(2, 2);
        ov.depth.p23 = cam.projection.at(2, 3);
        ov.depth.p32 = cam.projection.at(3, 2);
        ov.depth.p33 = cam.projection.at(3, 3);
        ov.depth.forward = cam.forward;
        ov.depth.scale = g_settings.world_scale;
        ov.depth.depth_texture = glx::target_depth(glx::kLeft);
        for (int e = 0; e < 2; e++) ov.eye_depth[e] = glx::target_depth(e == 0 ? glx::kLeft : glx::kRight);
    }
    quest::MinimapLayer minimap_layer;  // 0.6.1 the minimap on his wrist (not shown: none)
    if (fi.should_render) {
        if (three_d) {
            const OverlayTouch tch = g_overlay.prepare(ov, now);
            for (int h = 0; h < 2; h++) {
                if (tch.started[h]) clip(h, now, 0.22f, 0.02f, 0.03f, kFeelTouch);  // the tick as it meets one (next frame)
            }
            for (int e = 0; e < 2; e++) {
                int w = 0, h = 0;
                g_headset->target_size(e == 0 ? quest::kTargetLeftEye : quest::kTargetRightEye, w, h);
                const unsigned tex = g_headset->acquire(e == 0 ? quest::kTargetLeftEye : quest::kTargetRightEye);
                const int src = g_settings.eye_test == 1 ? 0 : g_settings.eye_test == 3 ? 1 : e;
                blit_to(glx::target_framebuffer(src == 0 ? glx::kLeft : glx::kRight), glx::target_width(glx::kLeft),
                        glx::target_height(glx::kLeft), tex, w, h);
                g_overlay.draw_eye(ov, tex, w, h, g_drawn_pose[e], g_drawn_fov[e], e);  // (0.6.4: its picture's view)
            }
            g_overlay.probe(ov);
            // (0.6.2: behind every menu in play; 0.6.4: each frame once the phone asked for the game's menu, till it comes)
            if (!g_snap_valid || ++g_snap_tick % 8 == 0 || g_phone_state == kPhoneGame) keep_snapshot(fi);
            // the eyes' pictures are from the views they were drawn with (a frame the game sent none: the last;
            // eyes_drawn_views above)
            g_headset->drawn_views(g_drawn_pose, g_drawn_fov);
            eyes = true;
            if (phone_live && g_phone_held) {
                // 0.6.4: the phone in his hand, seen from the views the eyes' pictures are from; in first person hidden
                // where his own fingers (the game's drawing, by the eye's depth) are nearer
                if (g_phone_camera && g_frames % 2 == 0) {
                    g_phone_gl.set_camera(glx::target_framebuffer(glx::kLeft), glx::target_width(glx::kLeft),
                                          glx::target_height(glx::kLeft));
                }
                if (g_phone_upload && !g_phone_java.empty()) {
                    g_phone_gl.set_screen(g_phone_java.data(), kPhonePicW, kPhonePicH);
                    g_phone_upload = false;
                }
                PhoneRenderer::Draw pd;
                pd.pose = phone_at;
                pd.spec = phone_spec_here;
                pd.left = phone_hand == 0;
                pd.screen = 1;
                pd.camera = g_phone_camera;
                pd.glow = g_phone_state == kPhoneLocked ? 0.8f : 1.0f;
                pd.hide = g_first_person && ov.depth.valid && (g_settings.eye_test == 0 || g_settings.eye_test == 5);
                pd.rows[0] = ov.depth.p22, pd.rows[1] = ov.depth.p23, pd.rows[2] = ov.depth.p32, pd.rows[3] = ov.depth.p33;
                pd.forward = ov.depth.forward;
                pd.scale = ov.depth.scale;
                pd.flip_x = ov.depth.flip_x;
                pd.flip_y = ov.depth.flip_y;
                int drawn = 0;
                for (int e = 0; e < 2; e++) {
                    int w = 0, h = 0;
                    const quest::Target t = e == 0 ? quest::kTargetLeftEye : quest::kTargetRightEye;
                    g_headset->target_size(t, w, h);
                    pd.depth = ov.eye_depth[e];
                    drawn += g_phone_gl.draw_eye(pd, g_headset->acquire(t), w, h, g_drawn_pose[e], g_drawn_fov[e]) ? 1 : 0;
                }
                g_phone_live_frames += drawn == 2 ? 1 : 0;
            }
            // smoother motion: both eyes' motion and depth from this frame's camera and the last
            if (g_warp_on) {
                const unsigned depth[2] = {glx::target_depth(glx::kLeft), glx::target_depth(glx::kRight)};
                crash::set_phase("vr: smoother motion's images");
                g_warp.frame(*g_headset, warp_view(glx::camera()), warp_body(), depth, res.drew);
            } else {
                g_warp.none();
            }
            // the HUD: it follows the gaze lazily even while empty (so it is where expected when the game draws on it
            // again); a game step with nothing on it for 10 drawn frames hides it (no copy, no layer to compose)
            const Pose hp = g_hud_last;
            if (res.drew) g_hud_empty_frames = res.ui_draws > 0 ? 0 : g_hud_empty_frames + 1;
            if (g_hud_empty_frames < 10) {
                int pw = 0, ph = 0;
                g_headset->target_size(quest::kTargetPanel, pw, ph);
                const unsigned panel_tex = g_headset->acquire(quest::kTargetPanel);
                blit_to(glx::target_framebuffer(glx::kHud), gw, gh, panel_tex, pw, ph);
                minimap_draw(panel_tex, pw, ph, minimap_layer);  // 0.6.1 the disc faded; the wrist's picture
                panel.visible = true;
                panel.blend = true;
                panel.pose = hp;
                panel.width = g_hud_last_w;
                panel.height = g_hud_last_h;
            }
        } else {
            if ((phone || play_menu) && g_snap_valid) {
                // the world as it was when the phone came out or the menu came up, dimmed behind it (still in the room)
                OverlayFrame dim;
                dim.touch = false;
                dim.blink = 0.45f;
                // 0.6.4: under the phone the world is turned into this frame's views (as the headset would turn it), so the
                // phone's body drawn on it is where his hand is, the menu's own layer on its glass
                Pose views[2];
                float view_fov[2][4];
                int bodies = 0;
                for (int e = 0; e < 2; e++) {
                    int w = 0, h = 0;
                    g_headset->target_size(e == 0 ? quest::kTargetLeftEye : quest::kTargetRightEye, w, h);
                    const unsigned tex = g_headset->acquire(e == 0 ? quest::kTargetLeftEye : quest::kTargetRightEye);
                    const bool turned = phone && phone_body &&
                                        g_phone_gl.draw_world(g_snap_tex[e], g_snap_pose[e], g_snap_fov[e], tex, w, h,
                                                              fi.eye[e], fi.fov[e]);
                    if (!turned) blit_to(g_snap_fbo[e], g_snap_w, g_snap_h, tex, w, h);
                    views[e] = turned ? fi.eye[e] : g_snap_pose[e];
                    std::copy(turned ? fi.fov[e] : g_snap_fov[e], (turned ? fi.fov[e] : g_snap_fov[e]) + 4, view_fov[e]);
                    g_overlay.draw_eye(dim, tex, w, h, views[e], view_fov[e]);
                    if (turned) {
                        PhoneRenderer::Draw pd;
                        pd.pose = phone_at;
                        pd.spec = phone_spec_here;
                        pd.left = phone_hand == 0;
                        pd.screen = 0;  // (the game's picture is the panel's layer on the glass)
                        bodies += g_phone_gl.draw_eye(pd, tex, w, h, views[e], view_fov[e]) ? 1 : 0;
                    }
                }
                g_phone_menu_frames += bodies == 2 ? 1 : 0;
                g_headset->drawn_views(views, view_fov);
                eyes = true;
            } else if (!phone && !play_menu) {
                g_snap_valid = false;
            }
            int pw = 0, ph = 0;
            g_headset->target_size(quest::kTargetPanel, pw, ph);
            blit_to(glx::target_framebuffer(glx::kLeft), gw, gh, g_headset->acquire(quest::kTargetPanel), pw, ph);
            panel.visible = !cine.black && !cine_wait;  // (0.6.2: black while a cutscene waits to go round him)
            if (phone && phone_body) {
                // 0.6.4: the menu's layer on the phone's glass, not seen through its back
                const Vec3 n = quest::rotate(phone_glass.orientation, Vec3{0, 0, 1});
                if (dot(n, fi.head.position - phone_glass.position) <= 0.0f) panel.visible = false;
            } else if (phone) {
                g_phone_flat_frames++;
            }
            panel.blend = false;
            panel.pose = screen;
            panel.width = screen_w;
            panel.height = screen_h;
        }
    }
    g_headset->show_minimap(minimap_layer);
    g_headset->show_pointer(layers);
    g_menu.show(*g_headset, now, env);
    // Show performance (option, off by default): twice a second
    {
        static double s_at = -1;
        static long s_frames = 0, s_missed = 0;
        static bool s_shown = false;
        if (g_settings.show_perf) {
            if (s_at < 0) {
                s_at = now;
                s_frames = g_frames;
                s_missed = g_headset->displays_missed();
            } else if (now - s_at >= 0.5) {
                const double fps = static_cast<double>(g_frames - s_frames) / (now - s_at);
                const long missed = g_headset->displays_missed() - s_missed;
                char line[128];
                std::snprintf(line, sizeof line, "%.0f FPS %.0f HZ %.1f MS MISS %ld FOV %d %s", fps,
                              static_cast<double>(g_headset->display_refresh()),
                              g_headset->last_work_seconds() * 1000.0, missed, three_d ? g_fov_level : 0,
                              three_d ? (g_cine_3d ? "CINE" : g_first_person ? "FIRST" : "THIRD") : "SCREEN");
                g_headset->show_performance(line);
                s_shown = true;
                s_at = now;
                s_frames = g_frames;
                s_missed = g_headset->displays_missed();
            }
        } else if (s_shown) {
            g_headset->show_performance(nullptr);
            s_shown = false;
            s_at = -1;
        }
    }
    if (!eyes) g_warp.none();
    // the profiler (option, on): the game's thread sampled for its first five minutes of 3D play
    if (g_settings.profile && three_d && g_profile_since < 0) {
        g_profile_since = now;
        profile::start();
    }
    if (profile::running()) {
        if (three_d) g_profile_frames++;
        if (now - g_profile_since > 300.0) {
            profile::report(static_cast<int>(g_profile_frames));
            profile::stop();
            LOGI("profile: stopped after five minutes of play");
        }
    }
    mark("vr: the frame to the headset (OpenXR)");
    const double t_fin0 = now_seconds();
    g_headset->finish_frame(eyes, false, panel);
    g_eyes_last = eyes && three_d;
    g_t_finish += (now_seconds() - t_fin0) * 1000.0;
    mark("gl: the game's state back");
    glx::restore_game_state();
    mark("the game's frame done");
    if (now - g_last_stats > 10.0) {
        g_last_stats = now;
        // the game camera's own field of view (its projection: what it draws and culls), for "Drawn around you"
        float cam_h = 0, cam_v = 0;
        if (cam.valid && std::fabs(cam.projection.at(0, 0)) > 1e-6f && std::fabs(cam.projection.at(1, 1)) > 1e-6f) {
            cam_h = 2.0f * std::atan(1.0f / std::fabs(cam.projection.at(0, 0))) * 180.0f / quest::kPi;
            cam_v = 2.0f * std::atan(1.0f / std::fabs(cam.projection.at(1, 1))) * 180.0f / quest::kPi;
        }
        LOGI("vr: frame %ld: %s%s, %d commands, %d camera draws, %d HUD draws, right eye %s (%d draws shared), camera %s "
             "(its FOV %.0f x %.0f deg), foveation %d, head %s", g_frames,
             three_d ? "3D" : (phone ? "phone" : menus ? "menus" : cine.screen ? "a cutscene's screen" : "big screen"),
             g_cine_3d ? " (a cutscene around him)" : g_first_person ? " (first person)" : "",
             res.commands, res.corrected_draws, res.ui_draws, res.replayed ? "drawn" : "not drawn", res.shared_draws,
             cam.valid ? "seen" : "not seen", cam_h, cam_v, three_d ? g_fov_level : 0,
             player_head_seen() ? "found" : "not found yet");
        eyes_report();
        if (g_t_frames > 0) {
            const double n = static_cast<double>(g_t_frames);
            LOGI("vr: CPU a frame: the game's step %.1f ms (the longest %.1f, %ld over 20 ms, %ld over 50), the right eye "
                 "and the port's work %.1f ms, the frame to the headset %.1f ms; the HUD %s", g_t_step / n, g_step_most,
                 g_steps_over20, g_steps_over50, g_t_end / n, g_t_finish / n,
                 g_hud_empty_frames >= 10 ? "hidden (the game draws nothing on it)" : "shown");
            g_t_step = g_t_end = g_t_finish = 0;
            g_step_most = 0;
            g_steps_over20 = g_steps_over50 = 0;
            g_t_frames = 0;
        }
        if (profile::running()) {
            profile::report(static_cast<int>(g_profile_frames));
            g_profile_frames = 0;
        }
        {
            const OverlayStats& ts = g_overlay.stats();
            if (ts.answers > 0 || ts.frames[0] + ts.frames[1] > 0) {
                const auto avg_mm = [&](int h) {
                    return ts.touching[h] > 0 ? ts.push_sum[h] / static_cast<double>(ts.touching[h]) * 1000.0 : 0.0;
                };
                LOGI("vr: the hand touch over 10 s: %ld answers (the depth %.0f cm to %.0f m); left: %ld points asked, %ld "
                     "at the hand, %ld nothing drawn, %ld past its reach, %ld his own; %ld fits (%ld edges, %ld implied, "
                     "%ld corners), %ld free; touching %ld of %ld frames, held out %.0f mm on average (%.0f at most)",
                     ts.answers, ts.depth_near * 100.0f, ts.depth_far, ts.asked[0], ts.seen[0], ts.nothing[0], ts.far[0],
                     ts.own[0], ts.fits[0], ts.edges[0], ts.implied[0], ts.corners[0], ts.none[0], ts.touching[0],
                     ts.frames[0], avg_mm(0), ts.push_most[0] * 1000.0f);
                LOGI("vr: the hand touch over 10 s: right: %ld points asked, %ld at the hand, %ld nothing drawn, %ld past "
                     "its reach, %ld his own; %ld fits (%ld edges, %ld implied, %ld corners), %ld free; touching %ld of %ld "
                     "frames, held out %.0f mm on average (%.0f at most); the surfaces carried with the world in %ld "
                     "frames (%.2f m at most), dropped at %ld jumps; his limbs given: %d",
                     ts.asked[1], ts.seen[1], ts.nothing[1], ts.far[1], ts.own[1], ts.fits[1], ts.edges[1],
                     ts.implied[1], ts.corners[1], ts.none[1], ts.touching[1], ts.frames[1], avg_mm(1),
                     ts.push_most[1] * 1000.0f, ts.carried, ts.carried_most, ts.cuts, ts.body_given);
            }
            g_overlay.clear_stats();
        }
        if (g_cutscenes > 0 || g_action_shot_frames > 0) {
            const CamStats ccs = engine_camera_stats();
            LOGI("vr: cutscenes so far: %ld (%ld around him in 3D, %ld on the screen; %.0f s; %s; option %s); around him "
                 "%ld frames, %ld of them from the hook's camera at the cutscene's (%ld engine builds, its basis held "
                 "straight up or down %ld), %ld camera cuts; %ld frames of finishers' and quick-time cameras, kept in play",
                 g_cutscenes, g_cine_3d_count, g_cine_screen_count, g_cutscene_seconds,
                 g_cine_3d ? "one around him now" : cine.screen ? "one on the screen now" : "none now",
                 g_settings.cutscenes == 0 ? "around you in 3D" : "on a screen", g_cine_frames, g_cine_owned,
                 ccs.cine_frames, ccs.cine_basis_held, g_cine_cuts_all, g_action_shot_frames);
            if (g_cine_frames > 30 && g_cine_owned == 0) {
                TVR_LOG_LIMITED(3, kWarn, "vr: a cutscene around him was never drawn from the hook's camera (not the "
                                          "main camera, or not the active one?): shown as the game's camera about the "
                                          "head, as third person");
            }
        }
        {
            float moved_m = 0, moved_deg = 0;
            const long moved = g_warp.moved_frames(moved_m, moved_deg);
            LOGI("vr: smoother motion %s: %ld frames given with motion, %ld of them cuts; the head's movement in the "
                 "motion, the room's movement through the world given in %ld frames (%.2f m and %.1f deg in a frame at "
                 "most)", g_settings.space_warp == 0 ? "off" : !g_headset->makes_frames() ? "not available"
                 : g_warp_on ? "on now" : "standing by", g_warp.frames(), g_warp.cuts(), moved, moved_m, moved_deg);
        }
        const CamStats cs = engine_camera_stats();
        if (three_d) {
            LOGI("vr: controls over 10 s: A as the jump %ld, finishers by a punch %ld, the game's A prompts shown %ld "
                 "frames (the finisher's %ld), in the air %ld frames, flips %ld so far; swing webs put in the hand that "
                 "holds the trigger %ld; the web from his posed hand: %ld line updates, %ld moved; left alone: not first "
                 "person %ld, not him %ld, unread %ld, no posed hand %ld, its start not his hand joint %ld (0x%08x; his "
                 "joints 0x%08x 0x%08x), the node's box flag %ld",
                 g_ctl.a_jumps, g_ctl.finisher_punches, g_ctl.a_prompt_frames, g_ctl.finisher_frames, g_ctl.air_frames,
                 g_flip.count, swing_hands_set(), cs.web_calls, cs.web_moves, cs.web_skip[0], cs.web_skip[1],
                 cs.web_skip[2], cs.web_skip[3], cs.web_skip[4], cs.web_start_seen, cs.web_hand_node[0],
                 cs.web_hand_node[1], cs.web_skip[5]);
            LOGI("vr: web pulls over 10 s: %ld gestures, %ld pulls up the game gave; in the game's combat states %ld frames "
                 "(the triggers fists only)", g_ctl.pull_gestures, web_pulls_given(), g_ctl.fight_frames);
            LOGI("vr: the phone so far: taken from behind the hip %ld times, grips pressed elsewhere %ld (option %d); "
                 "menus placed before him in play %ld", g_phone_grabs, g_phone_grips_elsewhere,
                 g_settings.phone_menus ? 1 : 0, g_menus_placed);
            if (g_phone_grabs > 0) {
                // 0.6.4: the phone drawn in both eyes, how it woke and went away, and what its screen says of itself
                LOGI("vr: the phone drawn: %ld frames in his hand in play, %ld under the game's menu, %ld flat%s (%.0f cm "
                     "long); woke by a look %ld, a tap %ld, the game's menu %ld; the Game app %ld times, %ld finger taps; put "
                     "away by the grip %ld, behind the hip %ld, B %ld, a fight %ld, else %ld; now %s",
                     g_phone_live_frames, g_phone_menu_frames, g_phone_flat_frames,
                     g_phone_gl.usable() ? "" : " (ITS SHADERS FAILED)", g_settings.phone_width * 100.0f, g_phone_woke_look,
                     g_phone_woke_tap, g_phone_woke_menu, g_phone_games, g_phone_touches, g_phone_away_grip,
                     g_phone_away_hip, g_phone_away_b, g_phone_away_fight, g_phone_away_other,
                     g_phone_state == kPhoneAway ? "away" : g_phone_state == kPhoneLocked ? "locked in his hand"
                     : g_phone_state == kPhoneUi ? "its screen on" : "the game's menu on it");
                if (!g_phone_broken && g_phone_cls != nullptr && g_ph_summary != nullptr) {
                    auto s = static_cast<jstring>(env->CallStaticObjectMethod(g_phone_cls, g_ph_summary));
                    if (java_ok(env, "the phone's summary", g_phone_broken) && s != nullptr) {
                        if (const char* text = env->GetStringUTFChars(s, nullptr)) {
                            LOGI("vr: the phone's screen: %s", text);
                            env->ReleaseStringUTFChars(s, text);
                        }
                        env->DeleteLocalRef(s);
                    }
                }
            }
            {
                // 0.6.1 the minimap: the objective's distance (the arrow's own "%d m"), how the disc was shown
                const minimap::Objective& o = g_mm_obj;
                float mf[9] = {};
                const bool frame_read = minimap::read_map_frame(mf);
                LOGI("vr: minimap (option %d: %s): the objective %s%s, id %d (%s), %.0f m away (nearest %.0f, farthest "
                     "%.0f over 10 s; reads %ld: %ld known, %ld none, %ld unread); the HUD's disc %.2f now, hidden %ld "
                     "of %ld frames, near %s, a fight %s; the wrist: %ld glances so far, on %ld frames, hand %d; the "
                     "map's frame %s %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f",
                     g_settings.minimap,
                     g_settings.minimap == 1 ? "on the wrist" : g_settings.minimap == 2 ? "always" : "near objectives",
                     o.seen == minimap::Seen::kKnown ? "known" : o.seen == minimap::Seen::kNone ? "none: " : "unread: ",
                     o.why, o.id, o.source == 1 ? "the arrow's" : o.source == 2 ? "the map's circle" : "-", o.metres,
                     g_mm_nearest, g_mm_farthest, g_mm_reads, g_mm_known, g_mm_none, g_mm_unread, g_mm_hud_alpha,
                     g_mm_hidden_frames, g_mm_frames, g_mm_near.near ? "yes" : "no", in_combat(now) ? "on" : "off",
                     g_mm_glance.glances, g_mm_wrist_frames, g_mm_glance.hand, frame_read ? "" : "(unread)", mf[0],
                     mf[1], mf[2], mf[3], mf[4], mf[5], mf[6], mf[7], mf[8]);
                g_mm_reads = g_mm_known = g_mm_none = g_mm_unread = g_mm_hidden_frames = g_mm_frames = 0;
                g_mm_wrist_frames = 0;
                g_mm_nearest = g_mm_farthest = -1;
            }
            const bool a_was = g_ctl.a_was;
            g_ctl = ControlCount{};
            g_ctl.a_was = a_was;
        }
        if (three_d && (!g_up_known || !g_projy_known || !g_yaw_sign_known)) {
            LOGI("vr: first person waits to learn: the world's up %s (%d frames seen), the projection's y %s (%d frames), "
                 "the turn's sign %s", g_up_known ? "known" : "not yet", g_up_vote_total,
                 g_projy_known ? "known" : "not yet", g_projy_votes[0] + g_projy_votes[1],
                 g_yaw_sign_known ? "known" : "not yet");
        }
        if (g_first_person || cs.owned_frames > 0) {
            const OwnedView hov = engine_camera_owned();
            float above = 0;  // his head above his model's root along the world's up (game units: ~170 at 100/m)
            if (hov.valid && g_up_known) above = (hov.raw_head[g_up_axis] - hov.root[g_up_axis]) * g_up_sign;
            LOGI("vr: first person: the engine's camera given the view in %ld frames (hook calls %ld: %ld another "
                 "camera, %ld not the active one, %ld no head, %ld a far shot, %ld the game holding its play%s); "
                 "his web: %ld line updates, %ld started at the hand; HUD markers: %ld, %ld on the panel; scene draws %ld, "
                 "spider-sense icons kept out of the eyes %ld, objective arrows %ld, builds before the actors left %ld, "
                 "call sites %d; the camera's "
                 "controller 0x%08x (%d deep, %d seen); his head %.2f m from him, %.0f units above his model's root, "
                 "the root %.2f m from him; stick forward: moved %.0f deg off the view's yaw, %.0f off the game camera's "
                 "(%d frames, move by head %s)",
                 cs.owned_frames, cs.calls, cs.not_main, cs.not_active, cs.no_head, cs.far_shot, cs.held,
                 engine_camera_play_held() ? ", held now" : "", cs.web_calls, cs.web_moves, cs.markers,
                 cs.markers_placed, cs.render_calls, cs.icons_hidden, cs.arrows_hidden, cs.pre_actor_skips,
                 cs.call_site_count, cs.controller_vt, cs.controller_depth, cs.controllers_seen, cs.head_to_player,
                 above, cs.root_to_player,
                 g_move_samples > 0 ? g_move_err_own / g_move_samples * 180.0 / quest::kPi : 0.0,
                 g_move_samples > 0 ? g_move_err_game / g_move_samples * 180.0 / quest::kPi : 0.0, g_move_samples,
                 g_settings.move_by_head ? "on" : "off");
            g_move_err_own = g_move_err_game = 0;
            g_move_samples = 0;
            LOGI("vr: first person, culling: %ld culling passes, %ld built from the eyes first, %ld not (the camera "
                 "stood %.2f m from the eyes as the last began, %.2f at most); occluders updated %ld times, %ld with the "
                 "camera off the eyes; far-size threshold %.2f -> %.2f; dynamic occlusion: enable byte %u, %u occluders "
                 "active (0.6.2: both 0 in first person), turned off at run time %ld times; the city's grid culler "
                 "%ld builds, buildings out to %.0f m",
                 cs.scene_draws, cs.scene_builds, cs.scene_misses, cs.cull_was_off, cs.cull_was_off_max,
                 cs.occluder_checks, cs.occluder_off, cs.threshold_game, cs.threshold_fp, cs.occl_enable, cs.occl_count,
                 cs.occl_turned_off, cs.grid_builds, cs.grid_far / 100.0f);
            const glx::skin::Status ik = glx::skin::status();
            LOGI("vr: first person, the body: his arms %s, the left followed the hand %ld and the right %ld of %ld frames, "
                 "his head hidden %ld; gestures: %ld punches, %ld web shots, %ld palm counters, %ld dodges, %ld "
                 "swings begun; a fist held %ld hand-frames of %ld frames; the punches' strokes %.1f m/s on average "
                 "(%.1f to %.1f; the threshold %.1f)",
                 ik.state == glx::skin::kFollowing ? "known" : ik.state == glx::skin::kLearning ? "being learned" :
                 ik.state == glx::skin::kOff ? "off" : "not found yet",
                 g_ik_posed_frames[0], g_ik_posed_frames[1], g_ik_frames, g_ik_head_hidden, g_gest.punches,
                 g_gest.thwips, g_gest.counters, g_gest.dodges, g_gest.swings, g_gest.fist_frames,
                 g_gest.frames, g_gest.punches > 0 ? g_gest.peak_sum / g_gest.punches : 0.0, g_gest.peak_least,
                 g_gest.peak_most, static_cast<double>(g_settings.punch_speed));
            const CombatStats cbs = combat_stats();
            LOGI("vr: the target by hand: SelectTarget %ld runs, aimed %ld (the setter called %ld), lines with no eye %ld, "
                 "with no enemy on them %ld, enemy set unreadable %ld; %d enemies near at the last line; %ld animation "
                 "events", cbs.select_calls, cbs.aimed, cbs.set_calls, cbs.no_owned_eye, cbs.none_on_line, cbs.bad_set,
                 cbs.last_count, cbs.events);
            LOGI("vr: the game over 10 s: his blows landed %ld, taken %ld, spider-sense %ld; punches and thwips %ld, %ld of "
                 "them followed by a blow landing within 1 s (%.0f ms on average, %.0f at most); the pick aimed by the "
                 "left hand %ld, the right %ld; animation events: landings %ld, swing webs %ld, web shots %ld left %ld "
                 "right, heavy blows %ld, counters %ld, steps %ld", g_gc.given, g_gc.taken, g_gc.sense, g_gc.strikes,
                 g_gc.strikes_landed, g_gc.strikes_landed > 0 ? g_gc.land_ms_sum / g_gc.strikes_landed : 0.0,
                 g_gc.land_ms_most, g_gc.aimed[0], g_gc.aimed[1], g_gc.landings, g_gc.swing_webs, g_gc.shots[0],
                 g_gc.shots[1], g_gc.heavy, g_gc.counters, g_gc.steps);
            g_gc = GameCount{};
            LOGI("vr: his body's state over 10 s (the game's own state machine, %ld steps its word): standing %ld, "
                 "running %ld, in the air %ld, on a wall %ld, swinging %ld, not known %ld steps (now %s, type %d; %.1f "
                 "m/s level, %.1f m/s up; the fastest fall %.1f m/s); his model's up off the world's %.0f deg on a wall "
                 "(%ld steps), %.0f elsewhere (%ld); his whole body followed the player's in %ld frames, his chest "
                 "turned toward the player's chest %.0f degrees at most, his head %.1f units at most from the player's",
                 g_body_from_game, g_body_counts[1], g_body_counts[2], g_body_counts[3], g_body_counts[4],
                 g_body_counts[5], g_body_counts[0],
                 player_move() == kMoveStanding ? "standing" : player_move() == kMoveRunning ? "running"
                 : player_move() == kMoveAir ? "in the air" : player_move() == kMoveWall ? "on a wall"
                 : player_move() == kMoveSwinging ? "swinging" : "not known",
                 player_move_type(), g_body_hspeed, g_body_vspeed, g_fall_most,
                 g_model_up_n[1] > 0 ? g_model_up_sum[1] / g_model_up_n[1] : 0.0, g_model_up_n[1],
                 g_model_up_n[0] > 0 ? g_model_up_sum[0] / g_model_up_n[0] : 0.0, g_model_up_n[0], g_ik_body_frames,
                 g_ik_turned_most, g_ik_head_off_most);
            LOGI("vr: the player's chest over 10 s (%ld frames): off his head's yaw %.0f deg on average (%.0f at most), off "
                 "the room's forward (0.6.0's target) %.0f (%.0f); his arm's reach %.1f units (stretched %.2f times his "
                 "44.1 cm); his wrist bent off his forearm left %.0f deg on average (%.0f at most), right %.0f (%.0f)",
                 g_chest_n, g_chest_n > 0 ? g_chest_head_sum / g_chest_n : 0.0, g_chest_head_most,
                 g_chest_n > 0 ? g_chest_room_sum / g_chest_n : 0.0, g_chest_room_most, g_ik_reach,
                 g_ik_reach / (44.08f * std::max(0.01f, g_settings.world_scale / 100.0f)),
                 g_ik_bend_n[0] > 0 ? g_ik_bend_sum[0] / g_ik_bend_n[0] : 0.0, g_ik_bend_most[0],
                 g_ik_bend_n[1] > 0 ? g_ik_bend_sum[1] / g_ik_bend_n[1] : 0.0, g_ik_bend_most[1]);
            LOGI("vr: felt over 10 s: the touch pushed in, left %ld frames at %.2f on average (%.2f at most), right %ld at "
                 "%.2f (%.2f); the web's pull %ld frames (%.2f at most); landings %ld (the fastest fall %.1f m/s); "
                 "haptics %s x%.2f (touch %d, swing %d, combat %d, sound %d)",
                 g_touch_n[0], g_touch_n[0] > 0 ? g_touch_sum[0] / g_touch_n[0] : 0.0, g_touch_most[0], g_touch_n[1],
                 g_touch_n[1] > 0 ? g_touch_sum[1] / g_touch_n[1] : 0.0, g_touch_most[1], g_tension_frames,
                 g_tension_most, g_landings_felt, g_landing_fell_most, g_settings.haptics ? "on" : "off",
                 g_settings.haptic_strength, g_settings.haptic_touch ? 1 : 0, g_settings.haptic_swing ? 1 : 0,
                 g_settings.haptic_combat ? 1 : 0, g_settings.haptic_sound ? 1 : 0);
            const SoundFeelStats sf = sound_feel_stats();
            LOGI("vr: 0.6.3 webs over 10 s: lines shot left %ld right %ld, caught %ld / %ld, strands drawn from the wrist %ld / "
                 "%ld frames, tugs %ld (at most %.1f of his weight on a line); wind %ld frames; the game's sound: %ld "
                 "buffers heard (%d Hz, %d channels), %ld blows (the strongest %.2f), %ld felt; his mask's pieces hidden "
                 "before his body %ld; the eyes' test %d",
                 g_web_shot_n[0], g_web_shot_n[1], g_web_held_n[0], g_web_held_n[1], g_strand_frames[0],
                 g_strand_frames[1], g_tugs, g_weights_most, g_wind_frames, sf.buffers, sf.rate, sf.channels, sf.blows,
                 sf.most, g_sound_blows, glx::skin::status().pieces_hidden, g_settings.eye_test);
            for (int h = 0; h < 2; h++) g_web_shot_n[h] = g_web_held_n[h] = g_strand_frames[h] = 0;
            g_tugs = g_wind_frames = g_sound_blows = 0;
            g_weights_most = 0;
            {
                const PhysStats& q = g_ps;
                const long caught = q.caught[0] + q.caught[1];
                LOGI("vr: 0.6.4 webs over 10 s (%s, %s): shot %ld/%ld, caught %ld/%ld (on a surface %ld/%ld; %.1f m away on "
                     "average), fell away %ld/%ld, pulled %ld/%ld, let go %ld/%ld (handed to the other hand %ld, the game's swing "
                     "over %ld, landed %ld, standing with it %ld); the depth answered %ld times (%ld finer, %ld hardly in the picture); the game's "
                     "swing entered %ld times, %ld hung from his web (rope %.1f m; the hand hauled %.1f m/s at most), %ld "
                     "frames with a pivot, %ld without, %ld refused, its line moved %ld times; strands drawn %ld/%ld frames",
                     g_settings.swing_style == 1 ? "the game's own" : g_physics_on ? "Physics" : "Physics, not in third person",
                     g_settings.web_attach == 1 ? "buildings only" : "anywhere", q.shots[0], q.shots[1], q.caught[0],
                     q.caught[1], q.surface[0], q.surface[1], caught > 0 ? q.caught_sum / caught : 0.0, q.missed[0],
                     q.missed[1], q.pulled[0], q.pulled[1], q.let_go[0], q.let_go[1], q.handed, q.cut_out, q.cut_land, q.stood,
                     q.answers, q.fine, q.unseen, q.enters, q.pivots, q.rope, q.haul_most, q.anchor_frames, q.anchor_no,
                     q.refused, q.lines, q.strand_frames[0], q.strand_frames[1]);
                const DriveStats ds = swing_drive_stats();
                LOGI("vr: 0.6.4 his speed on the webs over 10 s: %ld rides, %ld steps (%ld in the game's Swing), fastest %.1f "
                     "m/s, %.1f m risen at most, %ld zips asked (%.1f m/s at most) and %ld given, the web taken by the other "
                     "hand %ld/%ld, let go %ld (the last at %.1f m/s), flown on %ld, stopped by the world %ld steps, skimmed %ld, "
                     "the ground looked for %ld times and seen %ld",
                     ds.rides, ds.steps, ds.kept, ds.fastest, ds.highest, q.zips, q.zip_most, ds.zips, q.taken[0], q.taken[1],
                     ds.releases, ds.let_go_at, ds.flights, ds.blocked, ds.skims, ds.rays, ds.ray_hits);
                g_ps = PhysStats{};
                const SpideyStats ss = spidey_stats();
                LOGI("vr: 0.6.4 Spider-Sense over 10 s (%s, %.0f s between): asked %ld times, began %ld, refused by the game's "
                     "own slow motion %ld, made during its rest %ld; the game's sounds played for the port %ld, its slow-"
                     "motion update ran %ld times; the game's clock at %.0f%%",
                     g_settings.spidey_sense ? "on" : "off", g_settings.spidey_sense_cooldown, ss.asked, ss.started,
                     ss.refused, ss.not_ready, ss.sounds, ss.hook_runs, spidey_game_time_scale() * 100.0f);
            }
            LOGI("vr: his hands against the controllers (the IK's reach), the frames each arm was settled: left %ld frames, "
                 "the wrist %.1f cm off on average (%.1f at most), its line %.0f deg (%.0f); right %ld frames, %.1f cm "
                 "(%.1f), %.0f deg (%.0f)",
                 g_hand_err_n[0], g_hand_err_n[0] ? g_hand_err_sum[0] / g_hand_err_n[0] : 0.0, g_hand_err_most[0],
                 g_hand_err_n[0] ? g_hand_turn_sum[0] / g_hand_err_n[0] : 0.0, g_hand_turn_most[0], g_hand_err_n[1],
                 g_hand_err_n[1] ? g_hand_err_sum[1] / g_hand_err_n[1] : 0.0, g_hand_err_most[1],
                 g_hand_err_n[1] ? g_hand_turn_sum[1] / g_hand_err_n[1] : 0.0, g_hand_turn_most[1]);
            for (int h = 0; h < 2; h++) {
                g_hand_err_sum[h] = g_hand_err_most[h] = g_hand_turn_sum[h] = g_hand_turn_most[h] = 0;
                g_hand_err_n[h] = 0;
            }
            g_ik_body_frames = 0;
            g_ik_turned_most = g_ik_head_off_most = 0;
            for (long& c : g_body_counts) c = 0;
            g_body_from_game = 0;
            g_fall_most = 0;
            g_landings_felt = 0;
            g_landing_fell_most = -1;
            g_tension_frames = 0;
            g_tension_most = 0;
            g_chest_n = 0;
            g_chest_head_sum = g_chest_room_sum = 0;
            g_chest_head_most = g_chest_room_most = 0;
            for (int h = 0; h < 2; h++) {
                g_model_up_n[h] = 0;
                g_model_up_sum[h] = 0;
                g_touch_n[h] = 0;
                g_touch_sum[h] = 0;
                g_touch_most[h] = 0;
                g_ik_bend_n[h] = 0;
                g_ik_bend_sum[h] = 0;
                g_ik_bend_most[h] = 0;
            }
            g_gest = GestureCount{};
            g_ik_posed_frames[0] = g_ik_posed_frames[1] = 0;
            g_ik_head_hidden = g_ik_frames = 0;
        }
        g_gc = GameCount{};  // (counted in third person too: each line covers its own 10 s)
        // 0.6.0: each hook's runs at 2, 5 and 15 minutes after the first 3D frame (one that never ran is not reached)
        {
            static int s_runs_told = 0;
            const double played = g_first_3d_at >= 0 ? now - g_first_3d_at : 0.0;
            static const double kAt[3] = {120.0, 300.0, 900.0};
            static const char* const kWhen[3] = {"after 2 minutes of play", "after 5 minutes of play",
                                                 "after 15 minutes of play"};
            if (s_runs_told < 3 && played >= kAt[s_runs_told]) guest::report_runs(kWhen[s_runs_told++]);
        }
        // 0.6.0: once a minute, the process's memory (resident) and the runtime's lines this log kept
        static int s_ticks = 0;
        if (++s_ticks % 6 == 0) {
            long pages_total = 0, pages_resident = 0;
            if (FILE* f = std::fopen("/proc/self/statm", "r")) {
                if (std::fscanf(f, "%ld %ld", &pages_total, &pages_resident) != 2) pages_total = pages_resident = 0;
                std::fclose(f);
            }
            const double page_mb = static_cast<double>(sysconf(_SC_PAGESIZE)) / (1024.0 * 1024.0);
            LOGI("vr: memory %.0f MB resident (%.0f MB mapped); the runtime's lines: %ld kept here, %ld left to logcat; "
                 "frame %ld, %.0f s since the first 3D frame", pages_resident * page_mb, pages_total * page_mb, log_foreign_lines(),
                 log_foreign_dropped(), g_frames, g_first_3d_at >= 0 ? now - g_first_3d_at : 0.0);
        }
    }
}

}  // namespace

bool on_load(JavaVM* vm, JNIEnv* env) {
    g_vm = vm;
    g_view_choice = g_settings.view == 1 ? 2 : 0;
    g_big_screen = g_view_choice == 2;
    g_gl_lib = global_class(env, "com/gameloft/glf/GL2JNILib");
    g_gl_activity = global_class(env, "com/gameloft/glf/GL2JNIActivity");
    g_hid_bridge = global_class(env, "com/gameloft/android/ANMP/GloftASHM/GLUtils/controller/NativeBridgeHIDControllers");
    g_std_hid = global_class(env, "com/gameloft/android/ANMP/GloftASHM/GLUtils/controller/StandardHIDController");
    g_revived = global_class(env, "com/redmemories/asm2/Revived");
    g_opts = global_class(env, "io/github/moistman42069/tasm2revr/vr/InGameOptions");
    if (g_opts != nullptr) {
        const auto method = [&](const char* name, const char* sig) {
            jmethodID m = env->GetStaticMethodID(g_opts, name, sig);
            if (m == nullptr) {
                env->ExceptionClear();
                LOGW("vr: InGameOptions.%s%s not found", name, sig);
            }
            return m;
        };
        g_opts_open = method("open", "()Z");
        g_opts_close = method("close", "()V");
        g_opts_input = method("input", "(FFZZI)I");
        g_opts_render = method("render", "(Ljava/nio/ByteBuffer;)Z");
        g_opts_note = method("renderNote", "(Ljava/lang/String;Ljava/nio/ByteBuffer;)Z");
    }
    // 0.6.4 the phone's screen and the port's own sounds
    g_phone_cls = global_class(env, "io/github/moistman42069/tasm2revr/vr/PhoneUi");
    g_sound_cls = global_class(env, "io/github/moistman42069/tasm2revr/vr/VrSound");
    {
        const auto find = [&](jclass cls, const char* name, const char* sig) -> jmethodID {
            if (cls == nullptr) return nullptr;
            jmethodID m = env->GetStaticMethodID(cls, name, sig);
            if (m == nullptr) {
                env->ExceptionClear();
                LOGW("vr: the phone's %s%s not found", name, sig);
            }
            return m;
        };
        g_ph_open = find(g_phone_cls, "open", "()Z");
        g_ph_wake = find(g_phone_cls, "wake", "()V");
        g_ph_close = find(g_phone_cls, "close", "()V");
        g_ph_game_closed = find(g_phone_cls, "gameClosed", "(Z)V");
        g_ph_status = find(g_phone_cls, "status", "(Ljava/lang/String;)V");
        g_ph_options = find(g_phone_cls, "optionsChanged", "()V");
        g_ph_summary = find(g_phone_cls, "summary", "()Ljava/lang/String;");
        g_ph_input = find(g_phone_cls, "input", "(FFZZI)I");
        g_ph_render = find(g_phone_cls, "render", "(Ljava/nio/ByteBuffer;)Z");
        g_sound_play = find(g_sound_cls, "play", "(Ljava/lang/String;F)V");
        g_sound_hold = find(g_sound_cls, "hold", "(Z)V");
    }
    g_menu.set_card(&note_card);
    // 0.6.4 GameHooks (ours, in the game's process): the stall watchdog's clock, and its lines into this log (the
    // activity's pause/resume/focus and a stalled game thread's Java stack)
    g_hooks = global_class(env, "io/github/moistman42069/tasm2revr/vr/GameHooks");
    if (g_hooks != nullptr) {
        g_fid_hooks_frame = env->GetStaticFieldID(g_hooks, "lastFrame", "J");
        if (g_fid_hooks_frame == nullptr) env->ExceptionClear();
        JNINativeMethod note[] = {{"note", "(Ljava/lang/String;)V", reinterpret_cast<void*>(&j_hooks_note)}};
        if (env->RegisterNatives(g_hooks, note, 1) != JNI_OK) {
            env->ExceptionClear();
            LOGW("vr: GameHooks.note not registered: its lines stay out of this log");
        }
    }

    const char* lib = "com/gameloft/glf/GL2JNILib";
    const char* bridge = "com/gameloft/android/ANMP/GloftASHM/GLUtils/controller/NativeBridgeHIDControllers";
    g_nat.step = reinterpret_cast<decltype(g_nat.step)>(host_native(lib, "step"));
    g_nat.resize = reinterpret_cast<decltype(g_nat.resize)>(host_native(lib, "resize"));
    g_nat.init = reinterpret_cast<decltype(g_nat.init)>(host_native(lib, "init"));
    g_nat.init_gl = reinterpret_cast<decltype(g_nat.init_gl)>(host_native(lib, "initGL"));
    g_nat.touch = reinterpret_cast<decltype(g_nat.touch)>(host_native(lib, "touchEvent"));
    g_nat.key_down = reinterpret_cast<decltype(g_nat.key_down)>(host_native(lib, "OnKeyDown"));
    g_nat.key_up = reinterpret_cast<decltype(g_nat.key_up)>(host_native(lib, "OnKeyUp"));
    g_nat.hid_event = reinterpret_cast<decltype(g_nat.hid_event)>(host_native(bridge, "NativeHandleInputEvents"));
    g_nat.hid_connected = reinterpret_cast<decltype(g_nat.hid_connected)>(host_native(bridge, "NativeControllerConnected"));
    g_nat.hid_disconnected =
        reinterpret_cast<decltype(g_nat.hid_disconnected)>(host_native(bridge, "NativeControllerDisconnected"));
    if (g_nat.step == nullptr || g_nat.resize == nullptr || g_gl_lib == nullptr) {
        LOGE("vr: the game's step or resize is not in the runtime's table: VR is off");
        return false;
    }
    JNINativeMethod methods[] = {
        {"step", "()V", reinterpret_cast<void*>(&j_step)},
        {"resize", "(II)V", reinterpret_cast<void*>(&j_resize)},
        {"init", "()V", reinterpret_cast<void*>(&j_init)},
        {"initGL", "()V", reinterpret_cast<void*>(&j_init_gl)},
    };
    const int count = (g_nat.init != nullptr && g_nat.init_gl != nullptr) ? 4 : 2;
    if (env->RegisterNatives(g_gl_lib, methods, count) != JNI_OK) {
        env->ExceptionClear();
        LOGE("vr: RegisterNatives failed: VR is off");
        return false;
    }
    LOGI("vr: step, resize%s are the port's; touch %s, controller %s", count == 4 ? ", init, initGL" : "",
         g_nat.touch ? "yes" : "no", g_nat.hid_event ? "yes" : "no");
    return true;
}

}  // namespace tvr::vr
