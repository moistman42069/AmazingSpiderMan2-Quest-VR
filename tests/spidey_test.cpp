// SPDX-License-Identifier: GPL-3.0-or-later
// 0.6.4: the Spider-Sense's gesture and its rest between uses (src/native/vr/spidey_sense.h), on the PC: an open hand
// held at the temple and nothing else the player does in a fight or a swing.
// Run: python -I tools/test_spidey.py
#include <cstdio>
#include <functional>

#include "vr/spidey_sense.h"

using namespace tvr;
using quest::Quat;
using quest::Vec3;

static int g_bad = 0;
#define CHECK(c, ...) do { if (!(c)) { g_bad++; std::printf("FAIL %s:%d ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

namespace {

Quat about(Vec3 axis, float a) {
    const float s = std::sin(a * 0.5f);
    return Quat{axis.x * s, axis.y * s, axis.z * s, std::cos(a * 0.5f)};
}
struct Counts {
    int fire = 0, not_ready = 0, touched = 0, back = 0;
    double fire_at = -1;
};
const Vec3 kHead{0, 1.6f, 0};

// The hand at its temple in the pose: the controller's grip beside the eyes, pointing up.
SenseHand temple(int h, float side = 0.13f) {
    SenseHand s;
    s.valid = true;
    s.grip_pos = kHead + Vec3{h == 0 ? -side : side, 0.0f, 0.03f};
    s.aim_rot = about(Vec3{1, 0, 0}, 1.4f);  // (the aim pose's -z turned up)
    return s;
}
SenseHand at(Vec3 p, float grip = 0, float trigger = 0) {
    SenseHand s;
    s.valid = true;
    s.grip_pos = p;
    s.grip = grip;
    s.trigger = trigger;
    return s;
}

Counts run(SpideyGesture& g, double& now, double seconds, const std::function<SenseHand(double, int)>& hand, bool answer = true,
           bool enabled = true, bool play = true, Quat head = {0, 0, 0, 1}) {
    Counts c;
    const double dt = 1.0 / 72.0;
    const double t0 = now;
    for (; now - t0 < seconds; now += dt) {
        SenseInput in;
        in.now = now;
        in.enabled = enabled;
        in.play = play;
        in.cooldown = 20;
        in.head_valid = true;
        in.head.position = kHead;
        in.head.orientation = head;
        for (int h = 0; h < 2; h++) in.hand[h] = hand(now - t0, h);
        const SenseAsk a = g.update(in);
        if (a.fire) {
            c.fire++;
            c.fire_at = now - t0;
            if (answer) g.started(now, in.cooldown);
            else g.refused();
        }
        c.not_ready += a.not_ready;
        c.touched += a.touched;
        c.back += a.back;
    }
    return c;
}
const Vec3 kSide[2] = {{-0.25f, 1.0f, 0}, {0.25f, 1.0f, 0}};

}  // namespace

int main() {
    const auto rest = [](double, int h) { return at(kSide[h]); };
    for (int h = 0; h < 2; h++) {
        SpideyGesture g;
        double now = 10;
        run(g, now, 0.5, rest);
        const auto pose = [&](double, int k) { return k == h ? temple(h) : at(kSide[k]); };
        Counts c = run(g, now, 2.0, pose);
        CHECK(c.fire == 1 && c.fire_at >= 0.28 && c.fire_at < 0.45, "hand %d at its temple: once, after 0.3 s (%d, %.2f s)", h, c.fire, c.fire_at);
        CHECK(c.touched == 1, "hand %d: one tick as it comes there (%d)", h, c.touched);
        run(g, now, 1.0, rest);
        c = run(g, now, 1.0, pose);
        CHECK(c.fire == 0 && c.not_ready == 1, "again too soon: not ready, said once (%d, %d)", c.fire, c.not_ready);
        c = run(g, now, 20.0, rest);
        CHECK(c.back == 1, "its rest over: told once (%d)", c.back);
        c = run(g, now, 1.0, pose);
        CHECK(c.fire == 1, "... and it works again (%d)", c.fire);
    }
    {   // off, or not in play: nothing at all
        SpideyGesture g;
        double now = 10;
        const auto pose = [&](double, int) { return temple(1); };
        Counts c = run(g, now, 2, [&](double, int k) { return k == 1 ? temple(1) : at(kSide[0]); }, true, false);
        CHECK(c.fire + c.not_ready + c.touched + c.back == 0, "the option off: nothing");
        c = run(g, now, 2, [&](double, int k) { return k == 1 ? temple(1) : at(kSide[0]); }, true, true, false);
        CHECK(c.fire + c.not_ready + c.touched == 0, "in a menu: nothing");
        (void)pose;
    }
    {   // the game refused (its own slow motion on): no rest taken, the next touch works
        SpideyGesture g;
        double now = 10;
        const auto pose = [&](double, int k) { return k == 1 ? temple(1) : at(kSide[0]); };
        Counts c = run(g, now, 1, pose, false);
        CHECK(c.fire == 1, "asked once a touch (%d)", c.fire);
        run(g, now, 0.5, rest);
        c = run(g, now, 1, pose);
        CHECK(c.fire == 1, "refused: no rest taken (%d)", c.fire);
    }
    {   // the head turned and leaned: the temple goes with it
        SpideyGesture g;
        double now = 10;
        const Quat q = about(Vec3{0, 1, 0}, 1.1f);
        Counts c = run(g, now, 1, [&](double, int k) {
            SenseHand s = k == 1 ? temple(1) : at(kSide[0]);
            if (k == 1) {
                s.grip_pos = kHead + quest::rotate(q, s.grip_pos - kHead);
                s.aim_rot = about(Vec3{1, 0, 0}, 1.4f);
            }
            return s;
        }, true, true, true, q);
        CHECK(c.fire == 1, "his head turned: still his temple (%d)", c.fire);
    }
    struct Case {
        const char* what;
        std::function<SenseHand(double, int)> hand;
    };
    const auto swing = [](double t, double hz, float a) { return static_cast<float>(a * std::sin(6.2832 * hz * t)); };
    const Case never[] = {
        {"a fist at the temple (a guard)", [](double, int h) { SenseHand s = temple(h); s.grip = 1; return s; }},
        {"a web shot from beside the head", [](double, int h) { SenseHand s = temple(h); s.trigger = 1; return s; }},
        {"a hand waving past the head", [&](double t, int h) { SenseHand s = temple(h); s.grip_pos.z += swing(t, 1.5, 0.25f); return s; }},
        {"the hand at the other temple", [](double, int h) { return temple(1 - h); }},
        {"both hands up ahead, pointing on", [](double, int h) { return at(kHead + Vec3{h == 0 ? -0.15f : 0.15f, 0.05f, -0.45f}); }},
        {"a hand raised to greet", [](double, int h) { SenseHand s = temple(h, 0.35f); s.grip_pos.z -= 0.25f; return s; }},
        {"a hand behind the hip (the phone)", [](double, int h) { return at(Vec3{h == 0 ? -0.2f : 0.2f, 1.0f, 0.2f}); }},
        {"jabs", [&](double t, int h) { return at(Vec3{h == 0 ? -0.15f : 0.15f, 1.45f, -0.35f + swing(t, 2.5, 0.2f)}, 1); }},
        {"pointing ahead beside the head", [](double, int h) { SenseHand s = temple(h); s.aim_rot = Quat{0, 0, 0, 1}; return s; }},
    };
    for (const Case& k : never) {
        SpideyGesture g;
        double now = 10;
        const Counts c = run(g, now, 10, k.hand);
        CHECK(c.fire == 0, "%s: never (%d)", k.what, c.fire);
    }
    // the feel: strong at once, then fading to nothing; never out of range
    float most = 0;
    for (int h = 0; h < 2; h++) {
        CHECK(sense_tingle(0, h) > 0.9f && sense_tingle(3, h) == 0 && sense_tingle(-1, h) == 0, "the tingle starts strong and ends");
        for (float t = 0; t < 3; t += 0.01f) most = std::max({most, sense_tingle(t, h), sense_not_ready(t), sense_touch(t), sense_back(t)});
    }
    CHECK(most <= 1.0f, "never over full");
    std::printf("spidey_test: %s\n", g_bad == 0 ? "all cases hold" : "FAILED");
    return g_bad != 0;
}
