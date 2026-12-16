// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: Spider-Man's whole body following the player's (first person), on the game's own skeleton, in
// every suit.
//
// The game skins its characters on the GPU (character_vp.glsl, Shader_Android_GPUSkinning: 54 bone matrices a draw,
// each taking the mesh's bind pose straight to the world). The GL layer hands each skinned draw's palette here before
// the draw. 0.6.0: no learning and no mesh reading. His skeleton is a table (notes/swarm/session13/
// spiderman_skeleton.json, the same in all 10 of his meshes): 84 joints by name with their parents and bind poses,
// and the 54 skin slots with their inverse binds. So each joint's place this frame is palette[slot] * bind(joint),
// and a joint moved to N gives palette[slot] = N * inverse_bind[slot] (done as a change of the game's matrix:
// (N * G^-1) * palette[slot], so whatever scale the game draws him at stays).
//  - His palette is known by its head slot at his head node (vr/player.cpp) and his bones' lengths (another
//    character's palette fails it). Once a model, the palette is checked read-only against his engine nodes
//    (every "Bip001_*" under player+0x178: node+0x10 * inverse bind) and the result logged.
//  - Each frame, in the world: the whole body turned about the vertical through his head toward the player's chest
//    (standing: all of it; running: the legs the game's, the spine twisted up to 50 degrees; in the air or a swing:
//    part of it, the spine the rest; on a wall: none, the spine twisted about his own long axis); the pelvis lowered
//    and moved with the player's crouch and lean and the spine bent so his head is where the player's is (the thighs
//    hang from Spine: kept; in the air the whole of him moved instead); the legs two-bone to the game's own feet
//    (standing and running; the game's legs in the air or on a wall); the clavicles toward far hands; the arms two-bone
//    to the player's wrists, as long as the player's (0.6.1: stretched along the bones, at most 1.45 times his), the
//    elbows down, out and back and behind the hand, the hands turned as the controllers, the forearm's twist on
//    ForeTwist and ForeTwist1 (Forearm has no slot); the fingers curled as the player's; his head not drawn (first
//    person).
//  - Every part eases in and out over 0.15 s (no snaps); a lost hand eases out from where it was. Two poses blended
//    keep each joint's way round from frame to frame (the short way flips side when they come half a turn apart).
// The new matrices are drawn and recorded (the other eye's replay draws the same); other draws that frame with the
// same matrices (other parts of him, the silhouette pass) get the same.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace tvr::glx::skin {

struct Hand {
    bool valid = false;
    float wrist[3] = {};    // world (game units)
    float fingers[3] = {};  // world, unit: the way the fingers point
    float back[3] = {};     // world, unit: out of the back of the hand
    // thumb, first, middle, ring, little: 0 straight (the fingers flat in the palm's plane, the thumb straight and
    // level with the palm: an open hand laid flat) .. 1 a fist (the thumb across the palm, as his bind holds it below
    // the palm); below 0 bent back, down to kCurlLeast; past 1 drawn as 1, not finite as 0
    // (vr/overlay.cpp's touch hand is this hand: tools/test_ik.py checks the two agree at every curl)
    float curl[5] = {};
};

// The least curl drawn (a finger bent back past straight: vr/overlay.cpp's set_back_bend floor is the same).
constexpr float kCurlLeast = -0.2f;

struct Targets {
    bool on = false;        // first person and the setting on, this frame
    float head[3] = {};     // the head node (world)
    float up[3] = {};       // the world's up (unit)
    float right[3] = {};    // the view's right (world, unit)
    float forward[3] = {};  // the way the player's chest faces, level (world, unit): his body turns toward it
    float side[3] = {};     // the game camera's right (world, unit): mostly behind him, so his right
    float scale = 100;      // world units in a metre
    bool mirrored = false;  // the world's axes are a mirror of the room's (a left-handed view): cross products flip
    Hand hand[2];           // 0 left, 1 right (the player's)
    bool neck_valid = false;
    float neck[3] = {};     // 0.5.0: the player's own neck in the world (his leans toward it)
    // 0.5.3: his own skeleton's arm joints (the engine's nodes, world), 0 his left, 1 his right. 0.6.0: not needed
    // (the table names every joint); kept for the caller.
    bool joints_valid[2] = {false, false};
    float shoulder[2][3] = {}, elbow[2][3] = {}, wrist[2][3] = {};
    bool hide_head = false; // 0.5.3: first person: his head is not drawn (the eyes are in it)
    // What he is doing: 0 standing, 1 running, 2 in the air, 3 on a wall, 4 swinging (vr/body_state.h Move). It sets
    // the turn toward the player's chest, how his body follows the lean, and his legs (above).
    int body_state = 0;
    // 0.6.0: the player's lean: exactly the move the view is given on top of his head joint for the player's own neck
    // (the neck's movement from the anchor, in the world, game units; the fixed eye offset from the head joint left
    // out). His head joint is put at head joint + lean: the pelvis moved with the crouch (the feet planted standing),
    // the spine bent for the rest. Taken as up to 0.45 m level and -1.2 .. +0.4 m up (more is cut), and eased (a
    // recentre that zeroes it never jumps him). Not valid: taken from neck - head.
    bool lean_valid = false;
    float lean[3] = {};
    // 0.6.0: his body follows the player's (the whole-body turn, the lean and crouch, the legs, the arms). False (the
    // "neck camera", fp_body 0): nothing but the head's hiding; what was posed eases back to the game's.
    bool body_follow = true;
};

// The VR side, each frame before the game's draws that use it (or with on = false).
void set_targets(const Targets& t);

enum State { kOff = -1, kLooking = 0, kLearning = 1, kFollowing = 2 };
struct Status {
    State state = kLooking;          // kLooking: his palette not seen yet; kFollowing: his body follows
    bool posed[2] = {false, false};  // this frame: the player's left / right arm followed the hand
    bool head_hidden = false;        // this frame: his head was not drawn (first person)
    long pieces_hidden = 0;          // 0.6.3: small pieces on his head (the mask's lenses) hidden before his body came
    float upright_deg = 0;           // 0.6.2 this frame: in the air, his trunk turned back toward upright (degrees)
    bool body = false;               // this frame: his body followed the player's (turn, lean, legs: any of it)
    float turned = 0;                // this frame: degrees his chest was turned toward the view (whole body + twist)
    float head_off = 0;              // this frame: his head joint's distance from head + lean (game units)
    // 0.6.1, each of the player's hands, this frame: all of him and that arm fully posed (no ease under way: only then
    // is his wrist meant to be on the controller), his wrist as drawn, the way his hand points (world), and the bend
    // between his forearm and his hand (degrees).
    bool settled[2] = {false, false};
    float wrist[2][3] = {}, line[2][3] = {}, wrist_bend[2] = {};
    float reach = 0;                 // the player's reach as seen so far, shoulder to wrist (game units)
};
// After the frame's draws.
Status status();
// Each frame before the game's draws.
void begin_frame(long frame);
// A new GL context.
void reset();
// A buffer deleted or filled again (0.6.0: nothing is read from buffers; kept for the caller).
void forget_buffer(unsigned name);

// A skinned draw's vertices (0.6.0: not read any more; kept for the caller).
struct MeshRead {
    std::vector<float> pos;          // 3 a vertex (bind pose)
    std::vector<std::uint8_t> slot;  // 4 a vertex: palette slots
    std::vector<float> weight;       // 4 a vertex
};
struct MeshKey {
    unsigned pos_buffer = 0;
    std::uintptr_t pos_offset = 0;
    unsigned elem_buffer = 0;
    std::uintptr_t elem_offset = 0;
    int count = 0;
    bool operator==(const MeshKey& o) const {
        return pos_buffer == o.pos_buffer && pos_offset == o.pos_offset && elem_buffer == o.elem_buffer &&
               elem_offset == o.elem_offset && count == o.count;
    }
};
using Reader = bool (*)(void* ctx, MeshRead& out);

// A live skinned draw: `bones` its palette (`count` matrices, column-major, bind pose to world), `mask` its
// WeightMask. True when `out` (count matrices) holds the palette to draw with instead. (`key`, `read`, `ctx`: unused
// since 0.6.0.)
bool pose(const MeshKey& key, const float* bones, int count, const float mask[4], Reader read, void* ctx, float* out);
// 0.6.2: the next pose() is for a draw the eyes do not see (the sun's shadow map): his head is kept there, so his
// shadow has a head while the eyes (in it) do not see it. The GL layer says so before each skinned draw.
void set_draw_for_eyes(bool eyes);

// 0.6.0, for SpaceWarp and the touch: his limbs this frame as drawn, capsules in the world (game units): a[i] to b[i],
// radius[i]. Always the same parts in the same order, his left before his right: 0-1 upper arms (shoulder to elbow),
// 2-3 forearms (elbow to wrist), 4-5 hands (wrist to the middle finger's middle joint), 6-7 thighs (hip to knee), 8-9
// shins (knee to ankle), 10 the torso (pelvis to neck), then 11 the head (neck to the top of the head) only when it is
// drawn (in first person it is hidden, so 11). Radii (cm at his size, scaled as he is drawn): upper arm 5.5, forearm
// 4.5, hand 4.5, thigh 8, shin 6, torso 15, head 11. Returns how many were written (at most `max`); 0 when his palette
// was not drawn through pose() this frame (third person, not found, a frame with no draw of his).
int body_limbs(float a[][3], float b[][3], float radius[], int max);

}  // namespace tvr::glx::skin
