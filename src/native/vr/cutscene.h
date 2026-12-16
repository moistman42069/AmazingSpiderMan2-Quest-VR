// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: when the game plays a cutscene, and how it is shown (0.6.1: on a screen fixed in the room; 0.6.2:
// around him in 3D, option "cutscenes" 0, the default). Pure logic: the game's state is read by engine_camera.cpp
// (engine_camera_cutscene); the drawing is tasm2vr.cpp's: the big screen, or the engine's camera at the cutscene's
// own (CamPlan.at_game_camera) seen in stereo with the head free.
//
// Three kinds of camera drive the game's picture (libtasm2arm32.so, file addresses):
//  - play: one controller object (0x135148c) for every mode of the chase camera (walls, swinging, combat, aiming);
//  - an action shot: a finisher's or a quick-time event's camera (gamedata CameraAnimList.xml, 22 of them), started by
//    0x21c894. It stays play: the player is not thrown out to a screen for a finisher;
//  - a cutscene: the manager at 0x134fa88 has one (+4) and its byte +0xd is 1 from its start (0x263e78, 0x1df8e0) to its
//    end or skip (0x265698). The game itself asks that byte before it starts an action shot (0x21cee4).
// The last two share a controller class (vtable 0x12f4c08), so the class alone cannot tell them apart.
#pragma once

namespace tvr {

// What the game says this frame.
struct CutsceneRead {
    bool playing = false;      // a cutscene plays and its camera drives the picture
    bool action_shot = false;  // a finisher's or a quick-time event's camera does
};

struct CutsceneView {
    bool screen = false;   // the picture goes to the screen fixed in the room
    bool around = false;   // 0.6.2: the cutscene is drawn around him in 3D (the cutscene's camera, the head free)
    bool gap = false;      // ... its flag is down for a moment (its end, or the next one): kept black, never play
    bool entered = false;  // this frame it began (the screen is placed before the player now)
    bool left = false;     // this frame play is back (from the screen: recentred; both fade in)
    bool black = false;    // the first moments on the screen: nothing shown yet
    double seconds = 0;    // how long it lasted (as it leaves)
};

class Cutscene {
public:
    // Once a frame, before the view is chosen. `now` in seconds, never going back. `around`: the cutscene is drawn
    // around him in 3D (it begins and ends with the game's own flag: kAfter3d for a flag down a few frames, no
    // least time); else on the screen (kLeast, kAfter). Either may change while one plays (the option, live).
    CutsceneView update(const CutsceneRead& read, double now, bool around = false);
    bool on() const { return m_on; }
    bool on_screen() const { return m_on; }

    static constexpr double kLeast = 1.0;    // on the screen at least this long (one skipped as it starts)
    static constexpr double kAfter = 0.3;    // ... and this long after its end (the next one may follow at once)
    static constexpr double kBlack = 0.1;    // black before the screen shows
    static constexpr double kAfter3d = 0.1;  // around him: its flag down this long is its end (kept black till then)

private:
    bool m_on = false;
    double m_since = 0;  // on the screen since
    double m_seen = 0;   // the cutscene last seen playing
};

// The screen's height for its width: the game's picture as it is (gw x gh pixels), or, where the picture holds 16:9
// content whatever its pixels (wide_content), 16:9.
float cutscene_screen_height(float width, int gw, int gh, bool wide_content);

}  // namespace tvr
