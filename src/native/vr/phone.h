// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR 0.6.4: Spider-Man's phone, a real one in his hand (as the owner's GameCube Spider-Man 2 VR phone,
// VRPhone.cpp: a phone with a metal frame, black glass and a camera on its back, rigid in the grip, tilted to the eyes).
// Held in landscape: the game's own menu (its phone UI: map, skills, suits) is 16:9 and fills the glass, and the port's
// own phone screen (src/java/.../vr/PhoneUi.java: Home, GAME, MUSIC, STATUS, CAMERA, CONTROLS, HINTS, SETTINGS) is drawn
// 16:9 too, so the phone never turns in his hand. Everything here is original (made in code: no logo, no game art).
//  - phone_spec: its size from its length (the option "Phone size");
//  - build_phone_mesh: the body as triangles in the order they are drawn (the back and what is on it, the metal side,
//    the front glass, then the picture and the front camera): a convex body drawn with its back faces culled needs no
//    depth buffer of its own;
//  - phone_hold_pose: where it is in the hand (rigid in the grip, as the GameCube port's LocalPose);
//  - phone_looked_at: held up and read (its glass turned to the eyes, near them, in front of them): it unlocks;
//  - phone_touch: the other hand's fingertip on its glass (within 12 mm of it, over the picture): the picture's pixel;
//  - StickNav: the holding hand's stick as presses (up, down, left, right), repeated while held;
//  - PhoneRenderer: drawn by the port in each eye's picture, lit plainly, hidden behind Spider-Man's own fingers by the
//    eye's depth where the game draws him (first person, in play); its glass shows the phone's screen (Java's picture,
//    the camera's picture under it), or stays dark while the game's menu is its own layer on the glass.
// The pure parts (no GL) are tested on the PC: tests/phone_test.cpp (tools/test_phone.py).
#pragma once

#include <vector>

#include "rig.h"

namespace tvr {

struct PhoneSpec {
    float length = 0.17f;      // the long side (across, held in landscape), metres
    float height = 0.08f;      // the short side
    float thickness = 0.0085f;
    float corner = 0.010f;     // the outline's corner radius
    float chamfer = 0.0024f;   // the metal frame's rounding into each face
    float bezel = 0.0018f;     // black glass round the picture
    float screen_w = 0.12f;    // the picture (16:9), in the middle of the glass
    float screen_h = 0.0675f;
};

// The phone of that length (clamped 0.08 .. 0.60 m): a modern phone's proportions, the picture (`aspect` its width over
// its height: the game's own, 16:9) as large as the glass allows.
PhoneSpec phone_spec(float length, float aspect = 16.0f / 9.0f);

struct PhoneVertex {
    float pos[3];   // the phone's own space: x along its length (right on the screen), y up the screen, z out of the
                    // glass; the middle of the body at 0
    float nrm[3];
    float col[4];
    float uv[2];    // the picture (u right, v down from its top), for kind 1
    float kind;     // 0 lit paint, 1 the screen's picture, 2 glossy glass, 3 metal
};

// The body as triangles (three vertices each, counter-clockwise seen from outside), in draw order. `left`: held in the
// left hand (the camera module and the front camera at the other end from the hand). Returns the triangle count.
int build_phone_mesh(const PhoneSpec& s, bool left, std::vector<PhoneVertex>& out);

// The phone in the hand (tracking): `grip` the controller's grip pose (OpenXR: +X right, +Y up, -Z along the fist).
// As the GameCube port's (VRPhone::LocalPose, its default angle 30): it lies on the top of the fist, its short side
// forward along the fist and tilted up by `tilt_deg`, its glass to the eyes; held by its end, the rest of it toward the
// body's middle (the hand at its near end, as a phone is held in landscape in one hand).
quest::Pose phone_hold_pose(const quest::Pose& grip, bool left, const PhoneSpec& s, float tilt_deg = 30.0f);

// The middle of its glass (the screen's plane: the picture's pose for the poke and the pointer).
quest::Pose phone_glass_pose(const quest::Pose& phone, const PhoneSpec& s);

// Held up and read: the glass turned to the eyes within `deg`, its middle within `reach` metres of them and within
// `cone` degrees of where they look.
bool phone_looked_at(const quest::Pose& phone, const quest::Pose& head, float deg = 50.0f, float reach = 0.75f,
                     float cone = 55.0f);

// The other hand's fingertip and the phone's glass (`glass`: phone_glass_pose; the picture screen_w x screen_h in its
// middle). The finger touches when its tip is over the picture and within 12 mm in front of the glass (or pushed up to
// 3 cm through it: the tracked hand does not stop at the glass); once down it stays down until 20 mm off (no flicker).
// u, v: the picture's place (0..1 from its top left, as the screen's pixels are), clamped.
struct PhoneTouch {
    bool over = false;   // over the picture (a 5 % margin), within 5 cm in front of the glass: the finger owns it
    bool down = false;   // touching
    float u = 0.5f, v = 0.5f;
    float depth = 1.0f;  // metres in front of the glass (negative: through it)
};
constexpr float kPhoneTouchOn = 0.012f, kPhoneTouchOff = 0.020f, kPhoneTouchNear = 0.05f, kPhoneTouchThrough = 0.03f;
PhoneTouch phone_touch(const quest::Pose& glass, const PhoneSpec& s, quest::Vec3 tip, bool was_down);

// The holding hand's stick as presses: the first at 0.6 of a push, again after 0.45 s held, then every 0.12 s (as the
// VR menu's); a stick held as the phone wakes says nothing until it is let go.
constexpr int kPhoneNavUp = 1, kPhoneNavDown = 2, kPhoneNavLeft = 4, kPhoneNavRight = 8;
struct StickNav {
    int held = -1;       // the direction held (-1: wait for the centre first)
    double next = 0;
    // x right, y up (OpenXR); returns at most one kPhoneNav* bit
    int step(float x, float y, double now);
    void reset() { held = -1; }
};

#ifndef TVR_PHONE_NO_GL
class PhoneRenderer {
public:
    struct Draw {
        quest::Pose pose;      // the phone (tracking)
        PhoneSpec spec;
        bool left = false;     // the holding hand
        int screen = 0;        // 0 dark (the game's picture is its own layer on the glass), 1 the phone's screen
        bool camera = false;   // the camera's picture under the screen's (where the screen is clear)
        float glow = 1.0f;     // the screen's brightness
        // first person in play: hidden where the game drew something nearer (his fingers round it): as the web strands
        bool hide = false;
        unsigned depth = 0;    // the eye's depth (gl_layer target_depth)
        float rows[4] = {};    // the game's projection rows p22, p23, p32, p33
        float forward = -1, scale = 100;
        bool flip_x = false, flip_y = false;
    };
    // The phone's screen (Java's picture: RGBA, premultiplied, the top row first). False: not taken (no GL).
    bool set_screen(const unsigned char* rgba, int w, int h);
    // The camera's picture: the middle of the game's picture (`fbo`, w x h, upright as GL keeps it), copied small.
    bool set_camera(unsigned fbo, int w, int h);
    // The world behind the phone's menu: `snap` (a picture seen from `snap_eye`, its fov) turned into the eye's view
    // (`eye`, `fov`), as the headset would turn it (no parallax): the eye's picture is then from this frame's view, so
    // the phone drawn on it stays in the hand however the head has moved since.
    bool draw_world(unsigned snap, const quest::Pose& snap_eye, const float snap_fov[4], unsigned texture, int w, int h,
                    const quest::Pose& eye, const float fov[4]);
    // One eye: `texture` its swapchain picture (w x h), `eye` and `fov` (left, right, up, down) its view. False: not
    // drawn (no GL, a failed shader).
    bool draw_eye(const Draw& d, unsigned texture, int w, int h, const quest::Pose& eye, const float fov[4]);
    // The GL context was remade.
    void reset();
    bool usable() const { return !m_failed; }  // (true until a first draw finds its shaders broken)
    long eyes_drawn() const { return m_eyes; }
    long worlds_drawn() const { return m_worlds; }
    long screens_taken() const { return m_screens; }
    long camera_copies() const { return m_cameras; }

private:
    bool ensure();
    bool m_ready = false, m_failed = false;
    unsigned m_prog = 0, m_vao = 0, m_vbo = 0, m_fbo = 0;
    unsigned m_world_prog = 0, m_world_vao = 0;
    unsigned m_screen_tex = 0, m_cam_tex = 0, m_cam_fbo = 0;
    int m_screen_w = 0, m_screen_h = 0;
    bool m_cam_valid = false;
    int m_count = 0;           // vertices in the buffer
    float m_built_length = -1, m_built_screen = -1;
    bool m_built_left = false;
    long m_eyes = 0, m_worlds = 0, m_screens = 0, m_cameras = 0;
};
#endif

}  // namespace tvr
