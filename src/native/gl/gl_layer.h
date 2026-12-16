// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: the layer between RedMemories' runtime and the GPU driver.
//
// The runtime's imports of GL and EGL are pointed at this file's functions (core/got.cpp). With them it:
//  - draws the game's screen (framebuffer 0) into textures of ours: the flat screen, or each eye's picture;
//  - sends the game's 2D interface (its GameSWF programs) to a picture of its own in 3D play, the HUD;
//  - puts a matrix into every vertex shader (vr_eye_corr) that takes each draw of the game's camera from the camera's
//    view to an eye's;
//  - records the frame's GL commands as the game issues them for the left eye, then replays them for the right eye
//    (the game's code runs once a frame; the GPU draws the scene twice);
//  - finds the game's camera in the uniforms it uploads (its view-projection matrix, split into projection and view).
#pragma once

#include "core/got.h"
#include "core/mat.h"

namespace tvr::glx {

enum Target { kLeft = 0, kRight = 1, kHud = 2, kTargetCount = 3 };

enum class Mode {
    kFlat,    // the game's screen as it is (kLeft), its interface in it
    kStereo,  // kLeft and kRight each eye's, the interface in kHud
};

// The game's main camera as the frame's draws had it (column-major, column vectors, GL's clip space).
struct Camera {
    bool valid = false;
    Mat4 projection;  // view space to clip space
    Mat4 view;        // world to view space (rigid)
    bool transposed = false;  // the game uploads its matrices transposed (its shaders multiply vector * matrix)
    float forward = -1;       // the view space axis the camera looks along: -1 -Z (GL's), +1 +Z (Direct3D's)
    long frame = -1;
};

struct FrameResult {
    bool drew = false;          // the game drew its screen this frame
    bool replayed = false;      // the right eye was drawn
    int replay_errors = 0;      // GL errors seen after the replay
    int commands = 0;
    int corrected_draws = 0;
    int ui_draws = 0;
    int shared_draws = 0;       // draws the right eye's replay left out (a pass drawn once for both eyes)
    int corr_versions = 0;      // how many pairs of eye matrices its camera draws had (two cameras: more than 1)
    int hud_sheets = 0;         // interface draws over the whole screen left out of the HUD
    int plain_draws = 0;        // 0.6.4: draws on the scene's screen-sized pictures left as the game drew them (no eye
    int plain_depth_draws = 0;  // matrix: its passes; with depth on: what it placed by the screen)
};

// Points the runtime's imports at this layer; before the runtime's JNI_OnLoad.
bool install(const LoadedLib& runtime);

// The size the game draws its screen at (what its resize() is told).
void set_game_size(int width, int height);
int game_width();
int game_height();
// The real size of the eyes' pictures and of the game's own screen-sized surfaces (gl/scene_size.h), from the game's
// first surfaces on: told before its first frame. 0: the game's size.
void set_scene_size(int width, int height);

// Each native the game's GL thread calls (init, resize, step) says so first.
void enter_gl_thread();
bool context_changed();  // the GL context is not the one the targets were made in (then remade)

// One frame of the game: begin_frame before its step, end_frame after it.
// `corr[eye]`: the matrix for each eye's camera draws (stereo only).
void begin_frame(Mode mode, const Mat4& corr_left, const Mat4& corr_right);
FrameResult end_frame();

// The game's own GL state back, after the port's GL work between frames (swapchain copies, the headset's layers).
void restore_game_state();

unsigned target_texture(Target t);
unsigned target_framebuffer(Target t);
// A target's size this frame: the eyes' the scene's size, the HUD's and a flat frame's (asked for as kLeft) the game's.
int target_width(Target t);
int target_height(Target t);
// An eye's copy of the scene's depth this frame, half the game's size (0: none this frame). It is as the scene's own
// framebuffer has it: the camera's clip space, so upside down against the eye's picture where the game's projection
// flips y.
unsigned target_depth(Target t);
// The VR side reads the scene's depth: 0 no, 1 the left eye's (the hands' touch), 2 both eyes' (the motion for the
// headset's made frames too).
void set_want_depth(int eyes);
// First person: what is nearer the eyes than window depth `depth_start` is thinned out with an ordered dither, gone
// nearer than `depth_gone` (the camera's draws only; their window depth, the eye's projection). Off: false.
void set_fade(bool on, float depth_gone, float depth_start);

// The main camera of the last frame that showed one.
Camera camera();

// The VR side's matrices made again from the frame's own camera the moment its draws show it (stereo only): `corr`
// holds the frame's matrices, changed in place; false leaves them. Without it the matrices are begin_frame's alone (the
// last frame's camera).
using CorrSource = bool (*)(const Camera& cam, Mat4 corr[2]);
void set_corr_source(CorrSource fn);
// Foveated rendering of the game's scene (0.4.0): level 0 off .. 4 highest; each eye's straight-ahead point in its
// picture (NDC x, y). Put on the framebuffer the frame's camera draws go to, from the next frame.
void set_foveation(int level, const float focal[2][2]);
// A pass that is the same for both eyes (the shadow map) drawn once: the right eye's replay leaves it out (0.4.0).
void set_share_passes(bool on);

// Turns the right-eye replay off for good (it failed); flat from then on.
void disable_stereo(const char* why);
bool stereo_disabled();

}  // namespace tvr::glx
