// SPDX-License-Identifier: GPL-3.0-or-later
// 0.6.4 Physics swinging in the game: while the player holds a web, the game's Swing state (and the ReadySwing before it)
// keeps his animations, his turn and his collisions, and his speed is swing_physics.h's. Off the web, the speed he had goes
// on: the game would cut it to 25 m/s and pull him down at 30..52 m/s2. The addresses: notes/swarm/session24/swing_design.md.
#pragma once
#include "core/host.h"
#include "xr.h"

namespace tvr {

struct DriveHold {
    bool on = false;
    int id = 0;                    // RopeHold.id
    float anchor[3] = {0, 0, 0};   // where the web sticks (world, game units)
    float hand[3] = {0, 0, 0};     // the hand, from the player's point (world, game units)
};
struct DriveAsk {
    bool physics = false;          // Physics swinging, his own view
    bool boosted = true;           // option swing_boost
    DriveHold hold[2];
    float steer[3] = {0, 0, 0};    // the stick as a level way in the world, 0..1
    float per_metre = 100;
    int up_axis = 2;
    float up_sign = 1;
};
// Before each step of the game (the same thread; locked all the same).
void swing_drive_set(const DriveAsk& ask);
// A web zip: this much speed (world, m/s) the moment he is in the air or on the web; forgotten after 0.8 s.
void swing_drive_zip(const float mps[3]);

struct DriveState {
    bool riding = false;           // he swings on the port's speed (as of the last step)
    bool stood = false;            // ... and stands on something, a web still in hand: the swing is over
    float speed = 0;               // m/s
    float height = NAN;            // metres over what is under him
    float pull[2] = {0, 0};        // m/s2 each hand's web gave him in the last step
    float loose[2] = {0, 0};       // metres each rope is from taut
    bool skimming = false;
};
DriveState swing_drive_state();
struct DriveStats {
    long rides = 0, steps = 0, kept = 0, zips = 0, releases = 0, flights = 0, blocked = 0, skims = 0, rays = 0, ray_hits = 0;
    float fastest = 0, let_go_at = 0, highest = 0;  // m/s, m/s (the last let-go), m risen above the lowest of the last swing
};
DriveStats swing_drive_stats();    // since the last call

// The hooks (game_events.cpp lists them): the Swing state's update 0x2dae3c, ReadySwing's 0x2cb8a4, once a game step.
bool swing_update_hook(Cpu& cpu);
bool ready_swing_update_hook(Cpu& cpu);
void swing_drive_step();

}  // namespace tvr
