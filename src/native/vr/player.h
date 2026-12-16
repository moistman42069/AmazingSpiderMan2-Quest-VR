// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: where Spider-Man's head is in the game's world, for the first-person view.
//
// From the game's own skeleton (0.5.1; reversed from libtasm2arm32.so):
//  - the player character is the global at 0x134f4b0 (set by his class's setup at 0x2e4398, cleared at 0x2aec60;
//    the character update 0x312d0c, the fx code 0x3c943c and 0x3ebe50 all read it), his position at +0x20;
//  - his model's root scene node is at +0x178 (ref-counted);
//  - the game finds his "Bip001_Head" joint under it by name (0x7549bc: depth first, children's list at node+0xd4,
//    a child's link at child+4, its parent at child+0xd0, its name at *(node+0xc)) and takes its world position
//    with getAbsolutePosition (0x1538a4: the absolute matrix at node+0x10, its translation at node+0x40..0x48, or
//    the bounding box's centre when node+0xf4 has 0x800).
// The port walks the same tree itself, once, keeps the joint, and reads its world position each time the camera is
// built. Every read goes through process_vm_readv on our own process, so a wrong pointer is a failed read, never a
// crash.
#pragma once

#include <cstddef>
#include <cstdint>

#include "core/host.h"
#include "vr/body_state.h"

namespace tvr {

struct HeadFix {
    bool valid = false;
    float pos[3] = {};     // the head joint's world position (game units)
    float player[3] = {};  // the player's own position (his object's +0x20)
    float root[3] = {};    // his model root node's world position
};

// The head now (the camera hook, the game's thread). `frame` is the VR frame (for the log's pace).
HeadFix player_head_now(long frame);

// His hand joints, where his web lines start: 0 his left ("Bip001_L_Hand", player+0x618), 1 his right
// ("Bip001_R_Hand", player+0x614), read with the head. (0.5.1 searched "dummy_cast_*": those are Electro's.) 0 where
// not there.
std::uint32_t player_web_node(int hand);
// The player object the head was last read from (0 before).
std::uint32_t player_object();

// 0.5.3: his arm's joints from his own skeleton (game world): the hand joint the game keeps (player+0x614/0x618), its
// parent (the forearm, at the elbow) and that one's parent (the upper arm, at the shoulder). side 0 his left, 1 his
// right. False before the head was read this frame or when a joint is not there.
struct ArmJoints {
    float shoulder[3] = {}, elbow[3] = {}, wrist[3] = {};
};
bool player_arm_joints(int side, ArmJoints& out);

// 0.6.0: his whole skeleton by name. Every "Bip001_*" node under his model root (player+0x178) is found once (the
// game's own walk, bounded) and kept; found again when the player or his model changes (a suit). For each of the `n`
// names: `out[i]` its absolute matrix now (node+0x10, 16 floats, column-major as GL), `ok[i]` whether it was there.
// Returns how many were read; `model` (if given) a number that changes each time the skeleton is found again.
// Read-only (process_vm_readv: a wrong pointer is a failed read). The game's thread.
int player_joint_matrices(const char* const* names, int n, float (*out)[16], bool* ok, unsigned* model);

// Whether the head joint could not be found in a long while with the player there: first person is off then.
bool player_head_lost();
// Whether the joint has been found (for the log).
bool player_head_seen();

// 0.6.1: what he is doing: standing, running, in the air, swinging, on a wall or unknown (body_state.h), as settled
// after the last step. From the game's own state machine; where it cannot be read, tasm2vr's guess from his speed and
// lean. For anyone on the game's thread ("only in the air": player_move() == kMoveAir).
Move player_move();
// Whether that is the game's own word (false: the guess).
bool player_move_from_game();
// The innermost state's type as the machine has it now (body_state.h move_of_type), -1 where it cannot be read.
int player_move_type();
// Once after each step of the game (tasm2vr's update_body_state): reads the machine and settles player_move().
// `guess` counts only while the machine says nothing.
Move player_move_step(Move guess, double now);

// His own position (his object's +0x20, world, game units, Z up) as it is now: no head joint needed.
bool player_position(float out[3]);
// His model's own up (its root node's third axis, world, unit): the world's up on the ground, out of the wall on one.
// For the log: the first wall of the next test proves or disproves it. False where it cannot be read.
bool player_model_up(float out[3]);

// Copies `n` bytes of the game's memory at guest `address` into `out`; false where it is not mapped.
bool guest_read(std::uint32_t address, void* out, std::size_t n);

}  // namespace tvr
