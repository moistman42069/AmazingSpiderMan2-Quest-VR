// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: the player's options, as the launcher saved them (files/vr_settings.txt, key=value lines; the
// launcher's Options page writes it, LauncherActivity.java). Read once as the game starts.
#pragma once

#include <string>

namespace tvr {

struct Settings {
    // View
    int view = 0;                  // 0 3D (the game around you), 1 big screen (the game on a screen in a room)
    int camera = 1;                // 3D: 0 third person (the game's camera), 1 first person (Spider-Man's eyes; third
                                   // person by itself where his head is not found)
    float world_scale = 100.0f;    // the game's units in a metre (it builds in centimetres)
    bool level_horizon = true;     // the camera's tilt left to the head: the horizon stays level
    bool body_fade = true;         // first person: what is right at the eyes (his own head) thinned out, a dither
    // 0.6.0 first person: 1 his whole body follows you (full-body IK, the view on his head), 0 the view on his neck,
    // turning with your head only (moving your head does not move it), his body the game's own (no IK)
    int fp_body = 1;
    // 0.6.2 the game's cutscenes: 0 around you in 3D (its cutscene cameras in stereo, the head free to look round: the
    // engine's camera hung at the cutscene's, his body the game's), 1 on a screen fixed in the room (0.6.1's). Live.
    int cutscenes = 0;
    float screen_distance = 2.4f;  // the big screen (menus, cutscenes on a screen, and the big-screen view)
    float screen_width = 2.8f;
    float hud_distance = 1.5f;     // the game's HUD in 3D: a sheet ahead
    float hud_width = 1.25f;
    // 0.6.1 the game's minimap: 0 shown near an objective (hidden while swinging far from one), 1 on the wrist (turn
    // its underside to you and look at it), 2 always on the HUD (the game's own)
    int minimap = 0;
    // Performance
    int render_height = 1440;      // 0.6.4 default 1440 (the owner: each eye now shows the game's whole 133 deg picture). the game's screen height (its width 16:9); the eyes' pictures have as many dots
    float refresh = 72.0f;         // the headset's refresh rate (Hz)
    int foveation = 3;             // 0 off .. 4 highest (with dynamic foveation: the most it goes to)
    bool foveation_dynamic = true; // foveation raised only while frames run late, lowered again when they are on time
    bool boost = true;             // (0.3.0's key, read when cpu_level/gpu_level are not saved)
    int cpu_level = 3;             // 0 power saving, 1 sustained low, 2 sustained high, 3 boost (XR_EXT_performance_settings)
    int gpu_level = 3;
    int sharpen = 1;               // 0 off, 1 normal, 2 strong
    bool shared_shadows = true;    // the shadow map drawn once for both eyes (the right eye's replay skips it)
    // 0.6.0: smoother motion (Application SpaceWarp): 0 off (not set up at all), 1 on, 2 by itself (on while the game's
    // frames are late for the display, off when they fit). Read as the game starts.
    int space_warp = 2;
    bool profile = true;           // 0.6.0: where the game's frame time goes, sampled into the log for its first minutes
    // the game's own profile values (GameOptions_Android.json), handed to it as it reads them (game/game_options.cpp)
    int shadows = 2;               // 0 off, 1 on, 2 on but off while swinging (the game's top phone profiles)
    bool people_shadows = true;    // pedestrians', enemies' and mission characters' shadows
    int detail_distance = 2;       // 0.6.2 default far (the owner: render distance off). 0 near, 1 the game's own, 2 far (Culler_ClipDistance and the streaming LOD ranges)
    int view_distance = 1;         // 0 the game's own (4 km), 1 far (5 km, its top profiles') (CameraFarValue)
    // 0.5.0: the game's camera FOV times this (FovReductionFactorGround/Air; 1 = its own): it draws (culls) a wider
    // view than its camera's, so looking round in the headset does not find buildings and sky missing at the edges.
    float game_fov = 1.5f;
    int crowds = 0;                // 0 light (0.6.0 default: the processor is the limit), 1 the game's own, 2 busy
    int effects = 1;               // 0 reduced, 1 full (particles: SP_Ratio, SP_RemoveLevel)
    bool show_perf = false;        // a small line low in the view: frames a second, the frame's time, frames missed
    // Controls
    bool left_handed = false;      // the pointer and the right-hand actions on the left
    float deadzone = 0.15f;
    int turn = 0;                  // 0 smooth, 1 snap
    float turn_speed = 1.0f;       // smooth turning
    float snap_degrees = 45.0f;
    bool move_by_head = true;      // first person: the stick moves where you look
    bool gestures = true;          // punches and web shots
    bool head_dodge = true;        // a quick lean or duck dodges
    bool palm_counter = true;      // in a fight, an open palm pushed out counters (Y)
    float punch_speed = 2.0f;      // m/s a fist must be thrown at to count (Arkham Shadow's)
    bool swing_steer = true;       // the web hand steers a swing
    // 0.6.4 swinging (the owner's 0.6.3 test): 0 "Physics" (the default: a trigger shoots the web, it attaches, a pull of
    // that hand toward you swings on it; never a jump), 1 "The game's own" (0.6.3 exactly: the trigger jumps and swings)
    int swing_style = 0;
    // 0.6.4 where a web holds: 0 "Anywhere" (the default, the game's own: in the air, the sky included), 1 "Buildings
    // only" (it must hit something the game drew within reach, or it falls away)
    int web_attach = 0;
    bool swing_zip = true;         // 0.6.4 Physics: a strong yank on a web that holds throws him to it
    bool swing_boost = true;       // 0.6.4 Physics: a swing gains a little each time (off: as high as he came from)
    // 0.6.4 the Spider-Sense (off by default): an open hand held at the temple slows the game down for 3 s
    bool spidey_sense = false;
    float spidey_sense_cooldown = 20.0f;  // seconds from its start
    bool air_flip = true;          // 0.6.1: hold A in the air to flip (never on the ground)
    bool phone_menus = true;       // 0.6.2: the phone behind the hip (the grip there takes it out: the game's menu)
    float phone_width = 0.18f;     // metres: the phone's length (0.6.4; 0.6.3: the flat menu's, 0.30)
    // The hands
    bool hand_touch = true;        // they stop at what the game drew and the fingers curl over it
    // Haptics (as the owner's other ports: all of it, its strength, and each kind)
    bool haptics = true;
    float haptic_strength = 1.0f;  // 0..1.5
    bool haptic_combat = true;     // punches landing, blows taken, web shots
    bool haptic_swing = true;      // the web catching, its pull while you swing, letting go
    bool haptic_touch = true;      // the hands touching a surface
    bool haptic_menu = true;       // the pointer and the phone's taps
    bool haptic_sound = true;      // 0.6.3: the game's big sounds (blasts, crashes), in play and in cutscenes
    int eye_test = 0;              // 0.6.3: 0 off; 1 the left eye's picture in both; 2 its view drawn twice; 3 the right's
                                   // picture in both; 4 the game's own, nothing done to it; 0.6.4: 5 each eye's own
                                   // frustum (0.6.3's way; 0 is now the game's frustum from each eye's place)
    // Comfort and help
    bool hints = true;             // short notes the first times something is new
    bool vignette = false;         // the view narrows while the camera turns or moves fast
    float vignette_strength = 0.5f;
    bool snap_blink = true;        // a snap turn blinks

    std::string folder;            // the external files folder (the log)
    std::string data_folder;       // the internal files folder (this file, the hints already shown)
};

extern Settings g_settings;

void settings_load();
// A one-time note (hints): true the first time `key` is asked, then never again (remembered across runs).
bool first_time(const char* key);

}  // namespace tvr
