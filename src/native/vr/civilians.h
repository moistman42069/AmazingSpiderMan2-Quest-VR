// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: the city's people (0.6.0), with Arkham Shadow's feel: raise an open hand to a civilian in front of you
// and he greets you, by the game's own rules; meet a greeting civilian's raised hand and it is a high five.
//
// The game's pedestrians (reversed from libtasm2arm32.so; file addresses, + kGameLoadBias in memory):
//  - the pedestrian manager is the global at 0x134fc38 (the world update 0x21e534..0x21e54c loads it through GOT entry
//    0x133a774 and calls its update 0x262e70 with it); its update hands mgr+0x68 to 0x23ba50, which walks two
//    std::vector<Pedestrian*> at that +0x28 and +0x34: mgr+0x90 {begin, end, capacity} and mgr+0x9c;
//  - a pedestrian's vtable is 0x12f6a48 (written by its constructor 0x256994 only: 0x12f6f80 - 0x540 + 8); every entry
//    is checked for it before anything else is read, and before the one write;
//  - his position is +0x20 (the base constructor 0x2e3454 clears +0x20..+0x28; 0x23ba50 takes the player's +0x20 from
//    it, squared distance against 1e6 = 10 m);
//  - his model's root scene node is +0x178: the base constructor clears it (0x2e36c0), and the model setter 0x2e8094,
//    the SAME function at the SAME vtable slot +0x50 in the player's vtable (0x12fa4e0) and the pedestrian's
//    (0x12f6a98), stores the node it loaded (0x1cad68, the model cache 0x134fc50) there (0x2e8270); 0x27626c reads it
//    as a scene node (its bounding box). The port already walks the player's +0x178 for his joints (player.h). All 19
//    civilian and police meshes (cop_*, fashion_*, runner_*, suit_*, fireman_*) carry Bip001_Head, Bip001_L_Hand and
//    Bip001_R_Hand (read from the meshes in main.obb);
//  - his greeting cooldown is +0x300 (ms): condition 473 (PedestrianCanSeeMC, 0x24d0c8) greets only when it is <= 0,
//    and then only when he faces Spider-Man within 65 degrees (0x24d3f8: acos * 57.2958), setting it to 9000 + rand %
//    6000 (0x24d41c..0x24d44c); his update 0x265450..0x265470 counts it down to 0; his constructor sets 0 (0x256b64),
//    his spawn 9000 + rand % 6000 (0x2501d0). So 0 is a value the game itself keeps there, and writing it is the
//    game's own "he may greet again" (report_civilians.md 5.1). The graph pedestrian_MC then plays his greeting: half
//    of the time the wave (interaction_wave), cops their cheer;
//  - his facing is +0x19c (3 floats: 473 normalises it and compares it with the way to Spider-Man, 0x24d370..0x24d3f4).
//    The port greets only a civilian who faces him within 65 degrees: for the rest a cleared cooldown does nothing.
// His animation's name (0x276db4) is NOT read: it is three virtual calls deep (anim component +0x168, vtable 0x12f6198
// slot +0x2c = 0x23aea4 -> the animator at component+0x40, its current animation at animator+0xc, then that one's
// slots +0x3c and +0x44, of no fixed class). "He is greeting" is his cooldown jumping up (only 473 and the spawn set it
// up; a spawn moves him and is caught as a new person), "his hand is up" is his hand joint near his head joint's height:
// both plain reads.
// The applause sound (ev_sfx_npc_applause, played by 0x4ddf00) is NOT played: the port has never called the game's
// code, and that call needs guest memory for its handle, name and position. See report_civ.md.
// The joints are found as the player's are (the game's walk 0x7549bc: children at node+0xd4, the link at +4, the parent
// at +0xd0, the name at *(node+0xc); the world position at node+0x40, not when node+0xf4 has 0x800).
//
// Every read is guest_read (process_vm_readv: a wrong pointer is a failed read, never a crash); every walk is bounded.
// The one write (his cooldown, 0) goes to an object whose vtable and current value were read the same moment, on the
// game's thread between its steps.
//
// The parts below the I/O (namespace civ) are plain math, tested on the PC (tests/civilians_test.cpp,
// tools/test_civ.py); civilians.cpp builds them without the Android side when __ANDROID__ is not defined.
#pragma once

#include <cstdint>

namespace tvr {

// A hand of the player's in the game's world (game units), as Spider-Man's own arm is put there (arm_targets).
struct CivHand {
    bool valid = false;
    float palm[3] = {};     // the palm's centre (the wrist + 7 cm toward the fingers)
    float fingers[3] = {};  // the way the fingers point (unit)
    float back[3] = {};     // out of the back of the hand (unit): the palm faces the other way
    float curl[5] = {};     // thumb, first, middle, ring, little: 0 open, 1 a fist (HandInput's)
};

struct CivInput {
    bool active = false;    // first person in 3D play with the view the hook gave the engine this frame; else nothing
                            // happens (and a raised hand is forgotten)
    double now = 0;         // seconds (monotonic)
    float eye[3] = {};      // the eyes' centre the engine was given (world)
    float forward[3] = {};  // the view's forward (unit, world)
    float up[3] = {};       // the world's up (unit)
    float player[3] = {};   // the player's own position (his +0x20)
    float scale = 100;      // game units in a metre of the room (the world scale option)
    CivHand hand[2];        // 0 left, 1 right
};

struct CivilianEvents {
    bool greeted[2] = {};    // a raised open hand greeted a civilian in front (a light tick in that hand)
    bool answered[2] = {};   // ... and he began his greeting back (a second light tick)
    bool high_five[2] = {};  // the hand met a greeting civilian's raised hand (a firm clip)
    float five_at[2][3] = {};  // where (world): his hand's joint
    int nearby = 0;          // civilians within 10 m of him (the log)
};

// The game's thread, once a frame after the game's step (the pedestrians as that step left them).
CivilianEvents civilians_frame(const CivInput& in);

// For the log.
struct CivStats {
    int listed = 0;          // pedestrians in the game's two lists, the last frame
    int near = 0;            // within 3.5 m of him
    long greets = 0;         // raised hands that found a civilian
    long cleared = 0;        // ... whose cooldown was set back to 0 (the rest could greet already)
    long answered = 0, high_fives = 0;
    long joint_searches = 0, joints_found = 0;
    long bad_lists = 0;      // a list that did not look like a vector (skipped)
    long not_pedestrians = 0;  // entries without the pedestrian's vtable or with a cooldown out of its range (skipped)
};
CivStats civilians_stats();

namespace civ {

// The thresholds (game units: 100 a metre).
constexpr float kGreetRange = 1000.0f;   // the game's own: DistanceFromObj(MC) < 1000 in pedestrian_walk/_stand
constexpr float kGreetVertical = 400.0f; // not people far below him on a wall
constexpr float kGreetCone = 0.866f;     // cos 30 degrees off the view's forward (flat)
constexpr float kGreetNearest = 50.0f;   // not someone right at his feet
constexpr float kFaceCos = 0.4226f;      // he faces the player within 65 degrees (flat): 473's own test
constexpr double kRaiseHold = 0.25;      // the hand held up this long greets
constexpr double kRearm = 0.4;           // ... then lowered this long before it greets again
constexpr double kHandRepeat = 1.5;      // at most so often from one hand
constexpr double kResend = 3.0;          // his cooldown cleared at most so often
constexpr double kAnswerWindow = 3.0;    // his greeting beginning this soon after is the answer
constexpr double kGreetWindow = 8.0;     // a greeting civilian, for this long after it began (the wave is shorter)
constexpr int kRiseFrom = 2000;          // the cooldown rising by more than this, to 8000 or more: a greeting began
constexpr int kRiseTo = 8000;            // (473 and the spawn set 9000..14999; the update only counts down)
constexpr int kCooldownMost = 15000;     // a cooldown above this is not a pedestrian's
constexpr float kTeleport = 300.0f;      // moved more between reads: the pool gave the object to someone else
constexpr float kNear = 350.0f;          // his joints are read within this of the player
constexpr float kJointReach = 250.0f;    // a joint further than this from his +0x20 is not his
constexpr float kPedHandUp = -10.0f;     // his hand at most this far below his head joint: raised
constexpr float kFiveReach = 25.0f;      // the palm this close to his raised hand: contact (x scale / 100)
constexpr float kFiveLeave = 35.0f;      // ... and apart again past this (x scale / 100)
constexpr float kFiveOpen = 0.5f;        // the player's hand at least this open
constexpr double kFiveRepeat = 1.5;      // one high five per civilian so often
constexpr float kRaiseOpen = 0.6f;       // a greeting hand at least this open
constexpr float kRaiseHeight = -0.12f;   // the palm no lower than this under the eyes (metres of the room)
constexpr float kRaiseFingersUp = 0.5f;  // the fingers within 60 degrees of straight up
constexpr float kRaisePalmOut = 0.2f;    // the palm facing away from him (along the flat forward)
constexpr float kRaiseAhead = -0.10f;    // the palm not behind the eyes (metres)

constexpr int kMaxTracks = 128;

struct Track {
    std::uint32_t id = 0;        // the pedestrian (guest address); 0 a free slot
    float pos[3] = {};           // his +0x20
    float facing[3] = {};        // his +0x19c (as the game keeps it; normalised before use)
    int cooldown = 0;            // his +0x300 (ms), as last read (0 after the port wrote it)
    long seen = -1;              // the frame he was last read
    double greet_began = -1e9;   // his last greeting's start (the cooldown re-armed)
    double greet_sent = -1e9;    // the last time a raised hand cleared his cooldown
    double high_fived = -1e9;
    bool contact[2] = {};        // a player's hand against his raised hand
    // his joints this frame (world)
    bool joints = false;
    float head[3] = {};
    float hand[2][3] = {};       // 0 his left, 1 his right
    bool hand_ok[2] = {};
    // the I/O side's: his model's nodes, found once
    std::uint32_t root = 0, head_node = 0, hand_node[2] = {};
    long searched = -100000;     // the frame they were last looked for
    long name_checked = -1;
};

struct HandState {
    double raised_since = -1;    // < 0: not raised
    double lowered_since = -1e9;
    bool armed = true;
    double last_greet = -1e9;
};

struct State {
    Track track[kMaxTracks];
    HandState hand[2];
    std::uint32_t pending = 0;   // the civilian a raised hand greeted last, his answer awaited
    int pending_hand = 0;
    double pending_at = -1e9;
};

// How open a hand is: 1 - the mean of the four fingers' curls (each held to 0..1).
float openness(const CivHand& h);

// The greeting pose: the palm up about the eyes, open, fingers up, facing away. `fwd_flat` the view's forward with
// the up taken out (unit).
bool raised_open_hand(const CivHand& h, const float eye[3], const float fwd_flat[3], const float up[3], float scale);

// The view's forward with the up taken out (unit); false when it looks (nearly) straight up or down.
bool flat_forward(const float forward[3], const float up[3], float out[3]);

// The civilian to greet: in front within 30 degrees (flat), within 10 m and 4 m up or down of the player, facing the
// player within 65 degrees (flat), read this frame; the most central (a little for the nearer). -1: none.
int pick_target(const State& s, const CivInput& in, const float fwd_flat[3], long frame);

// His hand k raised (at most 10 cm below his head joint, along the world's up).
bool ped_hand_raised(const Track& t, int k, const float up[3]);

// Whether the port should set his cooldown to 0: only from a value the game itself keeps there (1..15000 ms).
bool cooldown_to_clear(int v);

// The slot for pedestrian `id` (found, or a free or stale one taken: stale = not read for 6 frames). Null: full.
Track* track_for(State& s, std::uint32_t id, long frame);
Track* find_track(State& s, std::uint32_t id);

// He was read this frame: his place and cooldown in; a jump (another person from the pool) starts him over; a rise of
// the cooldown is a greeting beginning.
void refresh(Track& t, const float pos[3], const float facing[3], int cooldown, double now, long frame);

// Whether he faces `target` within 65 degrees on the flat (473's test, without the up part).
bool faces(const Track& t, const float target[3], const float up[3]);

struct StepOut {
    CivilianEvents ev;
    int clear_slot = -1;  // the track whose cooldown the I/O side sets to 0 (then t.cooldown = 0)
};

// One frame of the logic, after the tracks were refreshed (and their joints read).
StepOut step(State& s, const CivInput& in, long frame);

// No input this frame (not first person, a menu): the hands' gestures and contacts are forgotten.
void idle(State& s);

}  // namespace civ

}  // namespace tvr
