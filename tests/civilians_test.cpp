// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: the city's people (src/native/vr/civilians.cpp, namespace civ) on the PC, with made-up civilians.
// Build and run: python -I tools/test_civ.py (clang++ from LLVM for Windows). Exit 0 when every case holds.
#include <cmath>
#include <cstdio>

#include "vr/civilians.h"

using namespace tvr;
using namespace tvr::civ;

namespace {

int g_failed = 0, g_passed = 0;

void check(bool ok, const char* what) {
    if (ok) {
        g_passed++;
    } else {
        g_failed++;
        std::printf("FAIL: %s\n", what);
    }
}

constexpr double kDt = 1.0 / 72.0;

// The world: +Z up, the player at the origin looking along -Y, his eyes 1.7 m up; 100 game units a metre.
CivInput base_input(double now) {
    CivInput in;
    in.active = true;
    in.now = now;
    in.eye[2] = 170;
    in.forward[1] = -1;
    in.up[2] = 1;
    in.scale = 100;
    for (int h = 0; h < 2; h++) {
        CivHand& c = in.hand[h];
        c.valid = true;
        // down at his side, relaxed
        c.palm[0] = h == 0 ? -25.0f : 25.0f;
        c.palm[1] = -5;
        c.palm[2] = 90;
        c.fingers[2] = -1;
        c.back[0] = h == 0 ? -1.0f : 1.0f;
        for (int f = 0; f < 5; f++) c.curl[f] = 0.3f;
    }
    return in;
}

// The greeting pose: up beside the head, open, fingers up, the palm toward the street in front.
void raise(CivHand& c, float x) {
    c.valid = true;
    c.palm[0] = x;
    c.palm[1] = -30;
    c.palm[2] = 178;
    c.fingers[0] = c.fingers[1] = 0;
    c.fingers[2] = 1;
    c.back[0] = 0;
    c.back[1] = 1;
    c.back[2] = 0;
    for (int f = 0; f < 5; f++) c.curl[f] = 0.05f;
}

// A civilian at (x, y, z) facing (fx, fy) with cooldown `cd`, read this frame; his joints: head 1.6 m up, his right
// hand raised (at the head's height + `hand_up`) 20 cm toward the player.
void put(State& s, std::uint32_t id, float x, float y, float z, float fx, float fy, int cd, double now, long frame,
         bool joints = false, float hand_up = 15.0f) {
    Track* t = track_for(s, id, frame);
    if (t == nullptr) return;
    const float pos[3] = {x, y, z}, facing[3] = {fx, fy, 0};
    refresh(*t, pos, facing, cd, now, frame);
    t->joints = joints;
    if (joints) {
        t->head[0] = x;
        t->head[1] = y;
        t->head[2] = z + 160;
        t->hand_ok[0] = true;  // his left hanging down
        t->hand[0][0] = x - 25;
        t->hand[0][1] = y;
        t->hand[0][2] = z + 90;
        t->hand_ok[1] = true;
        t->hand[1][0] = x + 20;
        t->hand[1][1] = y + 20;
        t->hand[1][2] = z + 160 + hand_up;
    }
}

void test_openness_and_pose() {
    CivInput in = base_input(0);
    CivHand h = in.hand[1];
    for (int f = 0; f < 5; f++) h.curl[f] = 0;
    check(std::fabs(openness(h) - 1.0f) < 1e-6f, "an open hand is 1");
    for (int f = 0; f < 5; f++) h.curl[f] = 1;
    check(std::fabs(openness(h)) < 1e-6f, "a fist is 0");
    h.curl[0] = 0;
    check(std::fabs(openness(h)) < 1e-6f, "the thumb does not count");
    for (int f = 0; f < 5; f++) h.curl[f] = 2.0f;
    check(openness(h) >= 0.0f, "curls are held to 0..1");

    float fwd[3];
    check(flat_forward(in.forward, in.up, fwd) && std::fabs(fwd[1] + 1) < 1e-6f, "flat forward of a level view");
    const float down[3] = {0, -0.1f, -0.995f};
    check(!flat_forward(down, in.up, fwd), "no flat forward looking straight down");
    const float pitched[3] = {0, -0.7071f, -0.7071f};
    check(flat_forward(pitched, in.up, fwd) && std::fabs(fwd[1] + 1) < 1e-4f && std::fabs(fwd[2]) < 1e-6f,
          "flat forward of a view looking 45 degrees down");

    flat_forward(in.forward, in.up, fwd);
    CivHand r;
    raise(r, 25);
    check(raised_open_hand(r, in.eye, fwd, in.up, in.scale), "the greeting pose");
    check(!raised_open_hand(in.hand[1], in.eye, fwd, in.up, in.scale), "a hand at the side is not raised");
    CivHand c = r;
    for (int f = 0; f < 5; f++) c.curl[f] = 0.9f;
    check(!raised_open_hand(c, in.eye, fwd, in.up, in.scale), "a raised fist does not greet");
    c = r;
    c.palm[2] = 150;
    check(!raised_open_hand(c, in.eye, fwd, in.up, in.scale), "a hand at the chest does not greet");
    c = r;
    c.fingers[1] = -1;
    c.fingers[2] = 0;
    check(!raised_open_hand(c, in.eye, fwd, in.up, in.scale), "fingers pointing ahead (a push) do not greet");
    c = r;
    c.back[1] = -1;
    check(!raised_open_hand(c, in.eye, fwd, in.up, in.scale), "the palm toward his own face does not greet");
    c = r;
    c.palm[1] = 30;
    check(!raised_open_hand(c, in.eye, fwd, in.up, in.scale), "a hand behind the head does not greet");
    c = r;
    c.valid = false;
    check(!raised_open_hand(c, in.eye, fwd, in.up, in.scale), "an untracked hand does not greet");
    // the world scale: the same room pose at 150 units a metre
    CivInput big = base_input(0);
    big.scale = 150;
    big.eye[2] = 255;
    CivHand b = r;
    b.palm[1] = -45;
    b.palm[2] = 267;
    check(raised_open_hand(b, big.eye, fwd, big.up, big.scale), "the greeting pose at world scale 150");
}

void test_tracks() {
    static State s;
    s = State{};
    put(s, 0x1000, 0, -500, 0, 0, 1, 5000, 0.0, 1);
    Track* t = find_track(s, 0x1000);
    check(t != nullptr && t->cooldown == 5000 && t->greet_began < -1e8, "a new civilian: no greeting from his first read");
    put(s, 0x1000, 0, -500, 0, 0, 1, 0, 0.1, 2);
    put(s, 0x1000, 0, -499, 0, 0, 1, 12000, 0.2, 3);
    check(t->greet_began == 0.2, "the cooldown jumping up is a greeting beginning");
    put(s, 0x1000, 0, -498, 0, 0, 1, 11990, 0.3, 4);
    check(t->greet_began == 0.2, "counting down is not a new greeting");
    t->high_fived = 0.25;
    put(s, 0x1000, 600, -498, 0, 0, 1, 14000, 0.4, 5);
    check(t->greet_began < -1e8 && t->high_fived < -1e8 && t->cooldown == 14000,
          "a jump of 6 m is another person (the pool): started over, not a greeting");
    put(s, 0x1000, 600, -498, 0, 0, 1, 0, 0.5, 6);
    put(s, 0x1000, 600, -498, 0, 0, 1, 9500, 5.0, 20);
    check(t->greet_began < -1e8, "a rise after he was unseen for many frames is not taken as a greeting");
    // the slots: full, then a stale one reused
    static State f;
    f = State{};
    for (int i = 0; i < kMaxTracks; i++) put(f, 0x2000 + 4 * i, 0, 0, 0, 0, 1, 0, 0, 1);
    check(track_for(f, 0x9000, 1) == nullptr, "all slots read this frame: no room");
    Track* r = track_for(f, 0x9000, 10);
    check(r != nullptr && r->id == 0x9000 && r->seen < 0, "a stale slot is taken for a new civilian");
    check(track_for(f, 0, 10) == nullptr, "no slot for a null pedestrian");
    check(cooldown_to_clear(1) && cooldown_to_clear(15000) && !cooldown_to_clear(0) && !cooldown_to_clear(-1) &&
              !cooldown_to_clear(15001),
          "only the game's own cooldown values are cleared");
}

void test_pick() {
    static State s;
    s = State{};
    CivInput in = base_input(1.0);
    float fwd[3];
    flat_forward(in.forward, in.up, fwd);
    const long fr = 7;
    put(s, 0x10, 0, 500, 0, 0, -1, 5000, 1.0, fr);       // behind him
    put(s, 0x20, 0, -1200, 0, 0, 1, 5000, 1.0, fr);      // 12 m ahead: too far
    put(s, 0x30, 300, -300, 0, 0, 1, 5000, 1.0, fr);     // 45 degrees off
    put(s, 0x40, 0, -400, 0, 0, -1, 5000, 1.0, fr);      // ahead, looking away
    put(s, 0x50, 0, -500, -600, 0, 1, 5000, 1.0, fr);    // 6 m below (he is on a wall)
    check(pick_target(s, in, fwd, fr) < 0, "nobody to greet: behind, too far, off to the side, looking away, below");
    put(s, 0x60, 80, -600, 0, -0.1f, 1, 5000, 1.0, fr);  // ahead, facing him
    put(s, 0x70, -150, -400, 0, 0.2f, 1, 5000, 1.0, fr); // ahead but further off the centre
    const int i = pick_target(s, in, fwd, fr);
    check(i >= 0 && s.track[i].id == 0x60, "the most central civilian who faces him is chosen");
    check(pick_target(s, in, fwd, fr + 1) < 0, "civilians not read this frame are not chosen");
    put(s, 0x80, 0, -20, 0, 0, 1, 5000, 1.0, fr);        // at his feet
    const int j = pick_target(s, in, fwd, fr);
    check(j >= 0 && s.track[j].id == 0x60, "not someone right at his feet");
    // 473's own facing test (65 degrees)
    Track t;
    t.pos[1] = -500;
    t.facing[0] = 0.8f;
    t.facing[1] = 0.6f;  // 53 degrees off
    check(faces(t, in.player, in.up), "53 degrees off: faces him");
    t.facing[0] = 0.95f;
    t.facing[1] = 0.31f;  // 72 degrees off
    check(!faces(t, in.player, in.up), "72 degrees off: does not");
    t.facing[0] = t.facing[1] = 0;
    check(!faces(t, in.player, in.up), "no facing: does not");
}

void test_greeting() {
    static State s;
    s = State{};
    double now = 10.0;
    long fr = 100;
    int greeted = 0, cleared_slot = -1, answered = 0;
    double greeted_at = -1;
    // 1 s with the right hand raised at a civilian 5 m ahead, cooldown 4000 (he would not greet by himself)
    for (int i = 0; i < 72; i++, fr++, now += kDt) {
        put(s, 0xA0, 0, -500, 0, 0, 1, 4000, now, fr);
        CivInput in = base_input(now);
        raise(in.hand[1], 25);
        const StepOut o = step(s, in, fr);
        if (o.ev.greeted[1]) {
            greeted++;
            greeted_at = now;
            cleared_slot = o.clear_slot;
        }
        check(!o.ev.greeted[0], "the lowered hand never greets");
        check(o.ev.nearby == 1, "one civilian within 10 m");
    }
    check(greeted == 1, "a raised hand held greets once");
    check(greeted_at - 10.0 >= kRaiseHold - 1e-9 && greeted_at - 10.0 < kRaiseHold + 2 * kDt, "after 0.25 s");
    check(cleared_slot >= 0 && s.track[cleared_slot].id == 0xA0, "his cooldown is to be cleared");
    s.track[cleared_slot].cooldown = 0;  // as the I/O side does after the write
    // the game's 473 grants the greeting: the cooldown jumps up
    for (int i = 0; i < 10; i++, fr++, now += kDt) {
        put(s, 0xA0, 0, -500, 0, 0, 1, i == 0 ? 0 : 11000, now, fr);
        CivInput in = base_input(now);
        const StepOut o = step(s, in, fr);
        if (o.ev.answered[1]) answered++;
        check(!o.ev.answered[0], "the answer is felt in the hand that greeted");
    }
    check(answered == 1, "his greeting back is answered once");
    // raised again at once: not before it was lowered 0.4 s and 1.5 s passed
    int again = 0;
    for (int i = 0; i < 20; i++, fr++, now += kDt) {
        put(s, 0xA0, 0, -500, 0, 0, 1, 10000, now, fr);
        CivInput in = base_input(now);
        raise(in.hand[1], 25);
        if (step(s, in, fr).ev.greeted[1]) again++;
    }
    for (int i = 0; i < 10; i++, fr++, now += kDt) {  // lowered only 0.14 s
        put(s, 0xA0, 0, -500, 0, 0, 1, 10000, now, fr);
        step(s, base_input(now), fr);
    }
    for (int i = 0; i < 72; i++, fr++, now += kDt) {
        put(s, 0xA0, 0, -500, 0, 0, 1, 10000, now, fr);
        CivInput in = base_input(now);
        raise(in.hand[1], 25);
        if (step(s, in, fr).ev.greeted[1]) again++;
    }
    check(again == 0, "a hand kept up (or lowered too briefly) greets only once");
    for (int i = 0; i < 40; i++, fr++, now += kDt) {
        put(s, 0xA0, 0, -500, 0, 0, 1, 10000, now, fr);
        step(s, base_input(now), fr);
    }
    int third = 0, clear = -1;
    for (int i = 0; i < 72; i++, fr++, now += kDt) {
        put(s, 0xA0, 0, -500, 0, 0, 1, 9000, now, fr);
        CivInput in = base_input(now);
        raise(in.hand[1], 25);
        const StepOut o = step(s, in, fr);
        if (o.ev.greeted[1]) {
            third++;
            clear = o.clear_slot;
        }
    }
    check(third == 1, "lowered 0.55 s, raised again: greets again");
    check(clear >= 0, "... and his cooldown is cleared again (3 s since the last)");
    // nobody there: no tick, and the hand stays ready for someone who walks in
    static State e;
    e = State{};
    int ticks = 0;
    for (int i = 0; i < 36; i++, fr++, now += kDt) {
        CivInput in = base_input(now);
        raise(in.hand[0], -25);
        if (step(e, in, fr).ev.greeted[0]) ticks++;
    }
    check(ticks == 0, "a raised hand with nobody in front: nothing");
    for (int i = 0; i < 5; i++, fr++, now += kDt) {
        put(e, 0xB0, 0, -500, 0, 0, 1, 0, now, fr);
        CivInput in = base_input(now);
        raise(in.hand[0], -25);
        const StepOut o = step(e, in, fr);
        if (o.ev.greeted[0]) {
            ticks++;
            check(o.clear_slot < 0, "a civilian at cooldown 0 needs no write");
        }
    }
    check(ticks == 1, "someone walks into the raised hand's view: greeted at once");
    // not active (third person, a menu): nothing, and a hand held up across it starts over
    static State q;
    q = State{};
    int g = 0;
    for (int i = 0; i < 10; i++, fr++, now += kDt) {
        put(q, 0xC0, 0, -500, 0, 0, 1, 5000, now, fr);
        CivInput in = base_input(now);
        raise(in.hand[1], 25);
        if (step(q, in, fr).ev.greeted[1]) g++;
    }
    {
        CivInput in = base_input(now);
        in.active = false;
        raise(in.hand[1], 25);
        const StepOut o = step(q, in, fr);
        check(!o.ev.greeted[1] && o.clear_slot < 0 && o.ev.nearby == 0, "inactive: nothing at all");
        fr++;
        now += kDt;
    }
    for (int i = 0; i < 10; i++, fr++, now += kDt) {
        put(q, 0xC0, 0, -500, 0, 0, 1, 5000, now, fr);
        CivInput in = base_input(now);
        raise(in.hand[1], 25);
        if (step(q, in, fr).ev.greeted[1]) g++;
    }
    check(g == 0, "0.14 s up, a break, 0.14 s up: no greeting (the hold starts over)");
}

void test_high_five() {
    static State s;
    s = State{};
    double now = 50.0;
    long fr = 1000;
    // a civilian 1 m ahead, greeting (his cooldown jumped), his right hand up at (20, -80, 175)
    put(s, 0xD0, 0, -100, 0, 0, 1, 0, now, fr, true);
    fr++;
    now += kDt;
    put(s, 0xD0, 0, -100, 0, 0, 1, 12000, now, fr, true);
    const double began = now;
    const float target[3] = {20, -80, 175};
    int fives = 0;
    // the player's right palm comes from 60 cm away to the civilian's hand in 0.4 s, stays 0.3 s, leaves
    for (int i = 0; i < 72; i++, fr++, now += kDt) {
        put(s, 0xD0, 0, -100, 0, 0, 1, 12000 - i * 14, now, fr, true);
        CivInput in = base_input(now);
        raise(in.hand[1], 20);
        const float k = static_cast<float>(i < 29 ? i / 29.0 : i < 50 ? 1.0 : 1.0 - (i - 50) / 22.0);
        for (int a = 0; a < 3; a++) in.hand[1].palm[a] = target[a] + (1 - k) * (a == 1 ? 60.0f : 0.0f);
        const StepOut o = step(s, in, fr);
        if (o.ev.high_five[1]) {
            fives++;
            check(std::fabs(o.ev.five_at[1][0] - 20) < 1e-3f && std::fabs(o.ev.five_at[1][2] - 175) < 1e-3f,
                  "the high five is where his hand is");
        }
        check(!o.ev.high_five[0], "the other hand did nothing");
    }
    check(fives == 1, "one high five for one touch");
    // back again 0.3 s later: too soon for the same civilian
    int soon = 0;
    for (int i = 0; i < 10; i++, fr++, now += kDt) {
        put(s, 0xD0, 0, -100, 0, 0, 1, 11000, now, fr, true);
        CivInput in = base_input(now);
        raise(in.hand[1], 20);
        for (int a = 0; a < 3; a++) in.hand[1].palm[a] = target[a];
        if (step(s, in, fr).ev.high_five[1]) soon++;
    }
    check(soon == 0, "a second touch within 1.5 s is not another high five");
    // away, then back after 1.5 s (still within his greeting): another
    for (int i = 0; i < 80; i++, fr++, now += kDt) {
        put(s, 0xD0, 0, -100, 0, 0, 1, 10000, now, fr, true);
        step(s, base_input(now), fr);
    }
    int later = 0;
    for (int i = 0; i < 5; i++, fr++, now += kDt) {
        put(s, 0xD0, 0, -100, 0, 0, 1, 10000, now, fr, true);
        CivInput in = base_input(now);
        raise(in.hand[1], 20);
        for (int a = 0; a < 3; a++) in.hand[1].palm[a] = target[a] + (a == 0 ? 10.0f : 0.0f);
        if (step(s, in, fr).ev.high_five[1]) later++;
    }
    check(later == 1 && now - began < kGreetWindow, "a second high five after 1.5 s apart");
    // a fist against his hand: no high five
    static State f;
    f = State{};
    put(f, 0xE0, 0, -100, 0, 0, 1, 0, now, fr, true);
    fr++;
    now += kDt;
    int fist = 0;
    for (int i = 0; i < 10; i++, fr++, now += kDt) {
        put(f, 0xE0, 0, -100, 0, 0, 1, 12000, now, fr, true);
        CivInput in = base_input(now);
        raise(in.hand[1], 20);
        for (int c = 0; c < 5; c++) in.hand[1].curl[c] = 0.9f;
        for (int a = 0; a < 3; a++) in.hand[1].palm[a] = target[a];
        if (step(f, in, fr).ev.high_five[1]) fist++;
    }
    check(fist == 0, "a fist is a punch, not a high five");
    // his hand down (no wave): no high five, even touching it
    static State d;
    d = State{};
    put(d, 0xF0, 0, -100, 0, 0, 1, 0, now, fr, true, -60.0f);
    fr++;
    now += kDt;
    int low = 0;
    for (int i = 0; i < 10; i++, fr++, now += kDt) {
        put(d, 0xF0, 0, -100, 0, 0, 1, 12000, now, fr, true, -60.0f);
        CivInput in = base_input(now);
        for (int a = 0; a < 3; a++) in.hand[1].palm[a] = d.track[0].hand[1][a];
        for (int c = 0; c < 5; c++) in.hand[1].curl[c] = 0;
        if (step(d, in, fr).ev.high_five[1]) low++;
    }
    check(low == 0, "his hand down: no high five");
    // not greeting (no rise of his cooldown): no high five
    static State n;
    n = State{};
    int quiet = 0;
    for (int i = 0; i < 10; i++, fr++, now += kDt) {
        put(n, 0x110, 0, -100, 0, 0, 1, 6000, now, fr, true);
        CivInput in = base_input(now);
        raise(in.hand[1], 20);
        for (int a = 0; a < 3; a++) in.hand[1].palm[a] = target[a];
        if (step(n, in, fr).ev.high_five[1]) quiet++;
    }
    check(quiet == 0, "a civilian who is not greeting: no high five");
    // the greeting long over (8 s): no high five
    static State o;
    o = State{};
    put(o, 0x120, 0, -100, 0, 0, 1, 0, now, fr, true);
    fr++;
    now += kDt;
    put(o, 0x120, 0, -100, 0, 0, 1, 12000, now, fr, true);
    int over = 0;
    for (int i = 0; i < 9 * 72; i++, fr++, now += kDt) {
        put(o, 0x120, 0, -100, 0, 0, 1, 11000, now, fr, true);
        CivInput in = base_input(now);
        if (i >= 8 * 72 + 10) {
            raise(in.hand[1], 20);
            for (int a = 0; a < 3; a++) in.hand[1].palm[a] = target[a];
        }
        if (step(o, in, fr).ev.high_five[1]) over++;
    }
    check(over == 0, "his greeting over: no high five");
    // the reach grows with the world scale: 30 cm off is out at 100, in at 150
    for (int sc = 0; sc < 2; sc++) {
        static State w;
        w = State{};
        put(w, 0x130, 0, -100, 0, 0, 1, 0, now, fr, true);
        fr++;
        now += kDt;
        int got = 0;
        for (int i = 0; i < 3; i++, fr++, now += kDt) {
            put(w, 0x130, 0, -100, 0, 0, 1, 12000, now, fr, true);
            CivInput in = base_input(now);
            in.scale = sc == 0 ? 100.0f : 150.0f;
            raise(in.hand[1], 20);
            for (int a = 0; a < 3; a++) in.hand[1].palm[a] = target[a] + (a == 1 ? 30.0f : 0.0f);
            if (step(w, in, fr).ev.high_five[1]) got++;
        }
        check(sc == 0 ? got == 0 : got == 1, sc == 0 ? "30 cm off at scale 100: no contact"
                                                     : "30 cm off at scale 150: contact");
    }
}

}  // namespace

int main() {
    test_openness_and_pose();
    test_tracks();
    test_pick();
    test_greeting();
    test_high_five();
    std::printf("civilians_test: %d passed, %d failed\n", g_passed, g_failed);
    if (g_failed == 0) std::printf("ALL PASS\n");
    return g_failed == 0 ? 0 : 1;
}
