// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR 0.6.0: smoother motion (Application SpaceWarp, XR_FB_space_warp). The game runs its own code 20 to 30 ms
// a frame on a Quest 3, so it cannot draw 72 new pictures a second. With this the game draws every other one (36 a
// second, which its step fits in) and the headset makes the ones between from the last picture, its depth and how each
// pixel moved: 72 a second in the eyes, the head's own movement always at the full rate.
//
// What this file gives the headset: an eye's motion image (GL_RGBA16F: each pixel's place in NDC this frame less the
// last frame's, as last frame's eye saw it: the head's own movement IN, as Meta's XrSpaceWarp sample does with its
// prevViewProjection; 0.6.1, session 19: 0.6.0 left the head out, so the headset took every head turn for the world
// moving against it: smearing and judder) and its depth, plus how the room moved through the game's world since the last
// frame (appSpaceDeltaPose = inverse(last frame's room in the world) * this frame's: the running, swinging and turning,
// which 0.6.0 gave as none). The world's motion comes from the two frames' cameras and the scene's depth; Spider-Man's
// own arms, legs and body from where his limbs were last frame (they move with the player, not with the world).
#pragma once

#include "core/mat.h"
#include "xr.h"

namespace tvr {

// What one frame was drawn from.
struct WarpView {
    bool valid = false;
    long frame = -1;           // the port's frame count
    int kind = 0;              // third person 0, first person 1, a cutscene around him 2 (0.6.2): a change is a cut
    long anchor = 0;           // the recentre it belongs to: a change is a cut
    Mat4 world_to_base;        // the game's world to the base head's camera space (the game's view axes and units)
    Mat4 base_to_clip[2];      // that space to each eye's clip space (as the scene was drawn)
    float axis[3] = {1, 1, -1};  // the view axes against tracking's (x right, y up, z back): signs
    quest::Pose base;          // the base head in the room
    float scale = 100;         // game units in a metre
    float near_m = 0, far_m = 0;  // what depth 0 and 1 stand for
    bool flipped = false;      // the scene is upside down against the eye's picture
    quest::Pose anchor_pose;   // the room's (the recentre's) frame in the headset's space: room = anchor^-1 * space
};

// A part of his body, a capsule in the game's world: drawn pixels inside it move as it does.
struct WarpLimb {
    float a[3] = {}, b[3] = {};
    float radius = 0;
};
constexpr int kWarpLimbs = 16;
struct WarpBody {
    bool valid = false;
    int count = 0;             // the same parts in the same order each frame
    WarpLimb limb[kWarpLimbs];
};

// The frame's motion, ready for the shader (pure math: tests/space_warp_test.cpp).
struct WarpMotion {
    bool cut = false;          // the motion says nothing: the headset makes no frame from it
    Mat4 back[2];              // an eye's clip space now to last frame's eye's clip space of the same still place
    Mat4 to_base[2];           // an eye's clip space to the base space
    Mat4 to_then[2];           // an eye's clip space now to LAST frame's base space (a still place)
    Mat4 clip_then[2];         // last frame's base space to that eye's clip space then
    bool delta_valid = false;  // `delta`: this frame's room (the headset's space) to last frame's, for the same place of
    quest::Pose delta;         // the game's world, metres (appSpaceDeltaPose); identity when the room stood still
    int limbs = 0;
    float limb_a[kWarpLimbs][4] = {}, limb_b[kWarpLimbs][4] = {};    // last frame's base space; a.w the radius, b.w 1 / |ab|^2
    float limb_da[kWarpLimbs][4] = {}, limb_db[kWarpLimbs][4] = {};  // where each end was, less where it is (same space)
};
WarpMotion warp_motion(const WarpView& then, const WarpView& now, const WarpBody& body_then, const WarpBody& body_now);

class SpaceWarp {
public:
    // Should the headset make every other frame now? `mode` 0 off, 1 on, 2 by itself: on while the game's frames take
    // longer than a display's time, off again when they would fit. Once a frame, in 3D play.
    bool wanted(int mode, bool play, double now, double work_seconds, double period_seconds);
    // After the eyes' pictures, before finish_frame: both eyes' motion and depth to the headset. `fresh` false: the
    // game drew nothing this frame (the last motion again).
    void frame(quest::Headset& headset, const WarpView& now, const WarpBody& body, const unsigned depth[2], bool fresh);
    // No motion this frame (menus, the big screen, the option off).
    void none();
    void reset();              // the GL context was remade
    bool given() const { return m_given; }
    long frames() { const long n = m_frames; m_frames = 0; return n; }  // since the last call (the log)
    long cuts() { const long n = m_cuts; m_cuts = 0; return n; }
    // 0.6.1: frames given with the room's movement (appSpaceDeltaPose), and its largest step (metres, degrees), since
    // the last call (the log)
    long moved_frames(float& most_m, float& most_deg) {
        const long n = m_moved;
        most_m = m_moved_most_m;
        most_deg = m_moved_most_deg;
        m_moved = 0;
        m_moved_most_m = m_moved_most_deg = 0;
        return n;
    }

private:
    bool ensure();
    bool draw(const quest::MotionTarget& target, unsigned depth, const WarpMotion& m, int eye, bool flipped);
    WarpView m_then;
    WarpBody m_body_then;
    bool m_given = false;
    bool m_failed = false;
    unsigned m_prog = 0, m_vao = 0, m_fbo = 0, m_sampler = 0;
    int m_u_back = -1, m_u_base = -1, m_u_flip = -1, m_u_count = -1, m_u_a = -1, m_u_b = -1, m_u_da = -1, m_u_db = -1,
        m_u_clip = -1, m_u_size = -1;
    Mat4 m_clip[2];
    bool m_auto_on = false;
    double m_auto_since = -1, m_auto_mean = 0;
    long m_frames = 0, m_cuts = 0;
    long m_moved = 0;
    float m_moved_most_m = 0, m_moved_most_deg = 0;
};

}  // namespace tvr
