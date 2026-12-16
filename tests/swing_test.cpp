// SPDX-License-Identifier: GPL-3.0-or-later
// swing_physics.h on the PC: python -I tools/test_swing.py
#include <cstdio>

#include "vr/swing_physics.h"

using namespace tvr;
using quest::Vec3;
static int g_bad = 0, g_all = 0;
#define CHECK(c, ...) do { g_all++; if (!(c)) { g_bad++; printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

struct Run {
    SwingState s;
    Vec3 at;
    SwingIn in;
    SwingTuning t;
    float ground = NAN;
    float top = -1e9f, low = 1e9f, fast = 0, far = 0;
    void step(float dt) {
        in.height = std::isfinite(ground) ? at.z - ground : NAN;
        swing_step(s, at, in, t, dt);
        at = at + s.move * dt;
        if (std::isfinite(ground) && at.z < ground) at.z = ground;
        top = std::max(top, at.z), low = std::min(low, at.z);
        fast = std::max(fast, quest::length(s.v));
        for (int h = 0; h < 2; h++) if (in.hold[h].on) far = std::max(far, quest::length(in.hold[h].anchor - at - in.hold[h].hand) - s.length[h]);
    }
    void run(float sec, float dt = 1.0f / 72) { for (float u = 0; u < sec; u += dt) step(dt); }
};

int main() {
    const Vec3 hand{0.2f, 0, 1.8f};
    // Real: let go of from level with the anchor, he rises as high on the other side
    for (float dt : {1.0f / 120, 1.0f / 72, 1.0f / 30}) {
        Run r;
        r.t = swing_tuning(false);
        r.at = {-20, 0, 0};
        r.in.hold[0] = {true, 1, Vec3{0.2f, 0, 1.8f}, hand};
        float over = -1e9f;
        bool past = false;
        for (float u = 0; u < 12 && !(past && r.s.v.z < 0 && r.at.x > 5); u += dt) {
            r.step(dt);
            if (r.at.x > 0) past = true, over = std::max(over, r.at.z);
        }
        CHECK(past && over > -1.2f && over < 0.8f, "Real, dt %.4f: as high as he came from, got %.2f (of 0)", dt, over);
        CHECK(std::fabs(r.low + 20) < 0.4f, "the arc's bottom a rope under, got %.2f", r.low);
        CHECK(r.far < 0.15f, "never past the rope, %.3f", r.far);
        CHECK(std::fabs(r.s.length[0] - 20) < 0.6f, "holding on reels nothing in: the rope is %.2f of 20", r.s.length[0]);
        const float v = std::sqrt(2 * 13.0f * 20);
        CHECK(std::fabs(r.fast - v) < 0.6f, "the speed of the fall at the bottom: %.1f of %.1f", r.fast, v);
    }
    // Boosted: momentum carries him higher than he came from
    {
        Run r;
        r.at = {-18, 0, -8};
        r.in.hold[1] = {true, 1, Vec3{0.2f, 0, 1.8f}, hand};
        const float from = r.at.z;
        bool past = false;
        float over = -1e9f;
        for (float u = 0; u < 8 && !(past && r.s.v.z < 0 && r.at.x > 3); u += 1.0f / 72) {
            r.step(1.0f / 72);
            if (r.at.x > 0) past = true, over = std::max(over, r.at.z);
        }
        CHECK(over > from + 1.0f, "Boosted: higher on the far side, from %.1f to %.1f", from, over);
    }
    // a fall into a web turns into the swing: the speed along the arc is all kept
    {
        Run r;
        r.at = {0, 0, 0};
        r.s.v = {12, 0, -9};
        r.in.hold[0] = {true, 1, Vec3{18, 0, 20}, hand};
        const float before = quest::length(r.s.v);
        r.run(1.2f);
        CHECK(r.fast > before, "down into the swing he gains, %.1f from %.1f", r.fast, before);
        CHECK(r.s.v.x > 8, "and goes on forward, %.1f", r.s.v.x);
    }
    // no web: a plain throw
    {
        Run r;
        r.at = {0, 0, 50};
        r.s.v = {10, 0, 10};
        r.run(1.0f);
        CHECK(std::fabs(r.s.v.x - 10) < 0.01f && std::fabs(r.s.v.z - (10 - 17)) < 0.3f, "free: %.2f %.2f", r.s.v.x, r.s.v.z);
    }
    // the hand: hanging still, 0.5 m drawn down lifts him 0.5 m; put back up, he sinks back; nothing is won
    {
        Run r;
        r.t = swing_tuning(false);
        r.at = {0, 0, 0};
        r.in.hold[0] = {true, 1, Vec3{0.2f, 0, 12}, hand};
        r.run(1.0f);
        const float hang = r.at.z;
        for (int i = 0; i < 36; i++) r.in.hold[0].hand.z -= 0.5f / 36, r.step(1.0f / 72);
        float top = r.at.z;
        CHECK(top > hang + 0.42f && top < hang + 0.75f, "drawn 0.5 m: he rises %.2f", top - hang);
        r.run(1.0f);
        CHECK(std::fabs(r.at.z - hang - 0.5f) < 0.16f, "and hangs there, %.2f", r.at.z - hang);
        for (int i = 0; i < 36; i++) r.in.hold[0].hand.z += 0.5f / 36, r.step(1.0f / 72);
        r.run(1.0f);
        CHECK(std::fabs(r.at.z - hang) < 0.25f, "the hand back up: he is back, %.2f", r.at.z - hang);
    }
    // hand over hand: five pulls, each hand taking the rope higher than the last, climb him
    {
        Run r;
        r.t = swing_tuning(false);
        const Vec3 anchor{0, 0, 14};
        r.at = {0, 0, 0};
        Vec3 low{0.05f, 0, 1.2f}, high{-0.05f, 0, 1.75f};
        r.in.hold[0] = {true, 1, anchor, high};
        r.run(0.6f);
        const float from = r.at.z;
        int id = 2;
        for (int k = 0; k < 6; k++) {
            const int h = k % 2, o = 1 - h;
            for (int i = 0; i < 24; i++) {
                r.in.hold[h].hand = r.in.hold[h].hand + (low - high) * (1.0f / 24);
                r.step(1.0f / 72);
            }
            r.in.hold[o] = {true, id++, anchor, high};
            r.step(1.0f / 72);
            r.in.hold[h].on = false;
            r.run(0.1f);
        }
        CHECK(r.at.z - from > 2.2f, "six pulls of 0.55 m climb him, %.2f m", r.at.z - from);
        CHECK(r.at.z < 13.0f, "never past where it sticks, %.2f", r.at.z);
    }
    // the street: a long web from low down skims, keeps its speed, never lands him
    {
        Run r;
        r.ground = 0;
        r.at = {0, 0, 14};
        r.s.v = {14, 0, -4};
        r.in.hold[0] = {true, 1, Vec3{26, 0, 30}, hand};
        float lowest = 1e9f, slow = 1e9f;
        for (int i = 0; i < 72 * 2; i++) {
            r.step(1.0f / 72);
            lowest = std::min(lowest, r.at.z);
            if (i > 20) slow = std::min(slow, quest::length(r.s.v));
        }
        CHECK(lowest > 0.55f, "his feet stay off the street, %.2f", lowest);
        CHECK(slow > 13.0f, "and the speed is kept, %.1f", slow);
    }
    // two webs at once bear him between them, and one let go leaves the other
    {
        Run r;
        r.t = swing_tuning(false);
        r.at = {0, 0, 0};
        r.in.hold[0] = {true, 1, Vec3{-8, 0, 12}, hand};
        r.in.hold[1] = {true, 2, Vec3{8, 0, 12}, hand};
        r.run(3.0f);
        CHECK(quest::length(r.s.v) < 4.5f && std::fabs(r.at.x) < 2.5f, "hung between two: %.2f m/s at %.2f", quest::length(r.s.v), r.at.x);
        r.in.hold[0].on = false;
        r.run(0.6f);
        CHECK(r.at.x > 0.3f, "one let go: he swings under the other, %.2f", r.at.x);
        CHECK(r.far < 0.2f, "never past a rope, %.3f", r.far);
    }
    // the speed's limit, bad numbers, a wall
    {
        Run r;
        r.at = {0, 0, 900};
        r.s.v = {30, 0, -40};
        r.run(3.0f);
        CHECK(r.fast <= r.t.most + 0.01f || quest::length(r.s.v) <= r.t.most + 0.3f, "the fastest: %.1f", quest::length(r.s.v));
        SwingState s;
        s.v = {NAN, 0, 0};
        swing_step(s, {0, 0, 0}, SwingIn{}, SwingTuning{}, 0.01f);
        CHECK(s.move.x == 0, "not a number moves nobody");
        s = SwingState{};
        s.v = {10, 5, 0};
        SwingIn in;
        in.wall = true;
        in.wall_out = {-1, 0, 0};
        swing_step(s, {0, 0, 0}, in, SwingTuning{}, 0.01f);
        CHECK(std::fabs(s.v.x) < 0.01f && s.v.y > 4.9f, "along a wall, not into it: %.2f %.2f", s.v.x, s.v.y);
        SwingBlock b;
        Vec3 v{10, 5, 0};
        for (int i = 0; i < 2; i++) CHECK(!b.step(v, {10, 5, 0}, {0, 5, 0}), "two steps are no wall");
        CHECK(b.step(v, {10, 5, 0}, {0, 5, 0}) && std::fabs(v.x) < 0.01f && v.y > 4.9f, "three are: %.1f %.1f", v.x, v.y);
        Vec3 w{10, 5, 0};
        SwingBlock c;
        for (int i = 0; i < 9; i++) c.step(w, {10, 5, 0}, {5, 2.5f, 0});
        CHECK(w.x == 10, "half as fast the same way (slow motion) is no wall");
    }
    // the yank
    {
        Yank y;
        float got = 0;
        double now = 1;
        for (int i = 0; i < 30; i++, now += 1.0 / 72) got = std::max(got, y.step(1.1f, now, 1.0f / 72));
        CHECK(got == 0, "a steady haul is no yank");
        now += 1;
        y.step(0, now, 1.0f / 72);
        int at = -1;
        for (int i = 0; i < 30; i++, now += 1.0 / 72) {
            const float p = y.step(3.0f, now, 1.0f / 72);
            if (p > 0 && at < 0) at = i, got = p;
            else CHECK(p == 0, "one yank, one zip");
        }
        CHECK(at >= 2 && at <= 6 && got == 3.0f, "a hard yank zips at once (frame %d)", at);
        CHECK(zip_speed(3) > 11 && zip_speed(1.7f) == kZipLeast && zip_speed(20) == kZipMost, "stronger is faster");
    }
    // the hand at the rope
    CHECK(rope_at_hand({0.1f, 0.4f, 0}, {0, 0, 0}, {0, 20, 0}) > 0.39f, "at it");
    CHECK(rope_at_hand({0.3f, 0.4f, 0}, {0, 0, 0}, {0, 20, 0}) < 0, "beside it");
    CHECK(rope_at_hand({0, -0.2f, 0}, {0, 0, 0}, {0, 20, 0}) < 0, "under the hand that holds it");
    CHECK(rope_at_hand({0, 2.5f, 0}, {0, 0, 0}, {0, 20, 0}) < 0, "out of reach");
    printf("swing_test: %d checks, %d failed\n", g_all, g_bad);
    return g_bad != 0;
}
