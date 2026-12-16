// SPDX-License-Identifier: GPL-3.0-or-later
// vr/body_state.h (0.6.1) on the PC: the game's state types to what he is doing, the tracker that steadies them, the
// fall meter, how strong a push into a wall and a landing are felt, the head's level yaw and the player's chest.
// Built by tools/test_body.py.
#include <cmath>
#include <cstdio>
#include <random>

#include "rig.h"
#include "vr/body_state.h"

using namespace tvr;

namespace {
int g_bad = 0, g_cases = 0;
void check(bool ok, const char* what, double v = 0) {
    g_cases++;
    std::printf("%s  %s (%g)\n", ok ? "PASS" : "FAIL", what, v);
    if (!ok) g_bad++;
}
constexpr float kDeg = 0.0174532925f;
constexpr double kStep = 1.0 / 30.0;  // the game's step
float wrapf(float a) { return std::remainder(a, 6.28318531f); }
}  // namespace

int main() {
    // ---- the types (the graphs' own numbers, as the report decoded them)
    {
        const int standing[] = {13, 14, 16, 24, 35, 40, 41, 43, 45, 53};
        const int running[] = {15, 33, 46, 47};
        const int swinging[] = {17, 19};
        const int air[] = {20, 21, 23, 25, 32, 34, 38, 44, 61};
        const int wall[] = {26, 27, 28, 29, 30, 31};
        const int nothing[] = {-1, 0, 1, 18, 22, 36, 37, 39, 49, 50, 51, 52, 255};
        bool ok = true;
        for (int t : standing) ok = ok && move_of_type(t) == kMoveStanding;
        for (int t : running) ok = ok && move_of_type(t) == kMoveRunning;
        for (int t : swinging) ok = ok && move_of_type(t) == kMoveSwinging;
        for (int t : air) ok = ok && move_of_type(t) == kMoveAir;
        for (int t : wall) ok = ok && move_of_type(t) == kMoveWall;
        for (int t : nothing) ok = ok && move_of_type(t) == kMoveUnknown;
        check(ok, "every decoded state type is its move; the ones that say nothing are unknown");
        check(move_guess(0, 0, 70, false, true) == kMoveWall && move_guess(0, 0, 0, true, true) == kMoveSwinging &&
                  move_guess(0, -3, 0, false, true) == kMoveAir && move_guess(2, 0, 0, false, true) == kMoveRunning &&
                  move_guess(0.5f, 0, 70, false, false) == kMoveStanding,
              "the guess (0.6.0's rules): a wall by the lean, a swing held, a fall, a run, else standing");
    }

    // ---- the tracker
    {
        MoveTracker m;
        double t = 10;
        Move got = kMoveUnknown;
        got = m.step(13, kMoveUnknown, t);
        check(got == kMoveStanding && m.from_game, "the game's first word is taken at once");
        // one step of a run never shows; two steps (0.067 s) do
        t += kStep;
        got = m.step(15, kMoveUnknown, t);
        t += kStep;
        const Move one = m.step(13, kMoveUnknown, t);
        check(got == kMoveStanding && one == kMoveStanding, "a state of one step never shows");
        t += kStep;
        m.step(15, kMoveUnknown, t);
        t += kStep;
        m.step(15, kMoveUnknown, t);
        t += kStep;
        got = m.step(15, kMoveUnknown, t);
        check(got == kMoveRunning, "a run held two steps shows (kSettle)");
        // braking and turning at a run are the run's; Idle ends it
        t += kStep;
        m.step(14, kMoveUnknown, t);
        t += kStep;
        got = m.step(16, kMoveUnknown, t);
        check(got == kMoveRunning, "braking and turning round at a run stay the run");
        for (int i = 0; i < 3; i++) t += kStep, got = m.step(13, kMoveUnknown, t);
        check(got == kMoveStanding, "Idle after it: standing");
        // a run, a jump of a step, then a state that says nothing (18: the web found no hold): the jump's word holds
        for (int i = 0; i < 3; i++) t += kStep, m.step(15, kMoveUnknown, t);
        t += kStep;
        m.step(32, kMoveUnknown, t);
        Move held = kMoveUnknown;
        for (int i = 0; i < 6; i++) t += kStep, held = m.step(18, kMoveRunning, t);
        check(held == kMoveAir && m.from_game,
              "a jump then a state that says nothing: the game's last word (the air), not the settled run");
        // the word kept kPassing seconds, then the guess
        for (int i = 0; i < 30; i++) t += kStep, held = m.step(18, kMoveWall, t);
        check(held == kMoveWall && !m.from_game, "past 0.8 s of saying nothing: the guess (after its own 0.25 s)");
        // a failed read: the guess at once (after its settle), and no guess: unknown
        for (int i = 0; i < 3; i++) t += kStep, m.step(26, kMoveUnknown, t);
        for (int i = 0; i < 10; i++) t += kStep, held = m.step(-1, kMoveStanding, t);
        check(held == kMoveStanding && !m.from_game, "the machine not read: the guess");
        t += kStep;
        held = m.step(-1, kMoveUnknown, t);
        check(held == kMoveUnknown && !m.from_game, "nothing read and no guess: not known");
        t += kStep;
        held = m.step(19, kMoveUnknown, t);
        check(held == kMoveSwinging, "after not known, the game's word at once (a swing)");
    }

    // ---- the fall meter
    {
        FallMeter f;
        double t = 50;
        float h = 80;
        bool spiky = false;
        // standing, then a fall at a steady 15 m/s for 2 s, then he lands (stops)
        for (int i = 0; i < 30; i++) t += kStep, f.step(h, t);
        const float still = f.peak;
        for (int i = 0; i < 60; i++) {
            t += kStep;
            h -= 15.0f * static_cast<float>(kStep);
            f.step(h, t);
            spiky = spiky || f.peak > 16.0f;
        }
        for (int i = 0; i < 3; i++) t += kStep, f.step(h, t);  // the landing's steps: he has stopped
        const float at_landing = f.peak;
        for (int i = 0; i < 20; i++) t += kStep, f.step(h, t);
        check(still < 0.01f, "standing: no fall", still);
        check(at_landing > 13.0f && at_landing < 15.5f && !spiky, "a 15 m/s fall still known as he lands", at_landing);
        check(f.peak < 0.5f, "0.6 s later: forgotten", f.peak);
        // a teleport (a respawn 40 m down in a step) is no fall; a gap of a second forgets the speed
        t += kStep;
        f.step(h - 40.0f, t);
        check(f.peak < 0.5f, "a teleport is no fall", f.peak);
        t += 1.0;
        f.step(h - 50.0f, t);
        check(f.peak < 0.5f && std::fabs(f.speed) < 1e-3f, "after a gap the speed starts again", f.speed);
        f.step(NAN, t + kStep);
        check(std::isfinite(f.peak) && std::isfinite(f.speed), "a height not read: nothing changes to NaN");
    }

    // ---- how strong things are felt
    {
        check(touch_strength(0) == 0 && touch_strength(0.005f) == 0 && touch_strength(NAN) == 0 &&
                  touch_strength(-1) == 0,
              "a hand only resting on a surface (under 6 mm in) feels nothing steady");
        check(std::fabs(touch_strength(0.02f) - 0.15f) < 0.01f && std::fabs(touch_strength(0.05f) - 0.30f) < 0.01f &&
                  std::fabs(touch_strength(0.10f) - 0.55f) < 0.015f && std::fabs(touch_strength(0.14f) - 0.75f) < 0.01f &&
                  touch_strength(1.0f) == touch_strength(0.14f),
              "2 cm 0.15, 5 cm 0.30, 10 cm 0.55, 14 cm and on 0.75", touch_strength(0.10f));
        bool up = true;
        for (int i = 1; i < 300; i++) up = up && touch_strength(i * 0.001f) >= touch_strength((i - 1) * 0.001f);
        check(up, "the further in, the stronger (never weaker)");
        const Feel3 unknown = landing_feel(-1), hop = landing_feel(1.5f), fall = landing_feel(25);
        bool rising = true;
        for (int i = 1; i < 40; i++) rising = rising && landing_feel(float(i)).amp >= landing_feel(float(i - 1)).amp;
        check(std::fabs(unknown.amp - 0.45f) < 1e-3f && hop.amp < 0.25f && fall.amp > 0.84f && fall.amp <= 0.85f &&
                  fall.fade > hop.fade && rising,
              "a landing: a hop a tap (0.22), a long fall a hard shake (0.85), unknown as 0.6.0's (0.45)", fall.amp);
    }

    // ---- the head's level yaw: tracking_yaw's for a level head, and still right looking straight down or up
    {
        std::mt19937 rng(3);
        std::uniform_real_distribution<float> u(-1, 1);
        float worst = 0;
        for (int i = 0; i < 2000; i++) {
            const float yaw = u(rng) * 3.14159f, pitch = u(rng) * 89.9f * kDeg, roll = u(rng) * 20.0f * kDeg;
            // yaw about Y, then pitch about the head's X, then roll about its Z
            const quest::Quat q = quest::yaw_quat(yaw) *
                                  quest::Quat{std::sin(0.5f * pitch), 0, 0, std::cos(0.5f * pitch)} *
                                  quest::Quat{0, 0, std::sin(0.5f * roll), std::cos(0.5f * roll)};
            const quest::Vec3 f = quest::rotate(q, {0, 0, -1}), up = quest::rotate(q, {0, 1, 0});
            const float fa[3] = {f.x, f.y, f.z}, ua[3] = {up.x, up.y, up.z};
            const float e = std::fabs(wrapf(level_yaw(fa, ua) - yaw)) / kDeg;
            // with roll the answer may lean by up to the roll times the pitch's sine; level heads exact
            const float allowed = 0.05f + std::fabs(roll / kDeg) * std::fabs(std::sin(pitch)) * 1.1f;
            worst = std::max(worst, e - allowed);
            if (i < 200) {
                const quest::Quat lq = quest::yaw_quat(yaw) *
                                       quest::Quat{std::sin(0.5f * pitch * 0.3f), 0, 0, std::cos(0.5f * pitch * 0.3f)};
                const quest::Vec3 lf = quest::rotate(lq, {0, 0, -1}), lu = quest::rotate(lq, {0, 1, 0});
                const float la[3] = {lf.x, lf.y, lf.z}, lb[3] = {lu.x, lu.y, lu.z};
                worst = std::max(worst, std::fabs(wrapf(level_yaw(la, lb) - quest::tracking_yaw(lq))) / kDeg - 0.05f);
            }
        }
        check(worst <= 0, "level_yaw: the head's yaw at any pitch to 90 deg (tracking_yaw's where both say)", worst);
        const float down_f[3] = {0, -1, 0}, down_u[3] = {-std::sin(0.7f), 0, -std::cos(0.7f)};
        check(std::fabs(wrapf(level_yaw(down_f, down_u) - 0.7f)) < 1e-4f, "looking straight down: still its yaw");
    }

    // ---- the player's chest
    {
        constexpr float dt = 1.0f / 72.0f;
        ChestYaw c;
        check(std::fabs(c.step(0.4f, 0, 0, dt) - 0.4f) < 1e-6f && c.known, "the chest begins at the head's yaw");
        // the head turns 90 degrees in 0.2 s: the chest comes along, never more than 35 degrees behind
        float behind = 0;
        for (int i = 0; i < 15; i++) {
            const float head = 0.4f + 90.0f * kDeg * std::min(1.0f, (i + 1) / 14.4f);
            c.step(head, 0, 0, dt);
            behind = std::max(behind, std::fabs(wrapf(head - c.yaw)));
        }
        check(behind <= 35.0f * kDeg + 1e-4f, "a head turned 90 degrees quickly: the chest at most 35 behind it",
              behind / kDeg);
        // held there: the chest settles on the head in a few seconds
        for (int i = 0; i < 72 * 3; i++) c.step(0.4f + 90.0f * kDeg, 0, 0, dt);
        check(std::fabs(wrapf(c.yaw - (0.4f + 90.0f * kDeg))) < 3.0f * kDeg, "the head held: the chest on it in 3 s",
              wrapf(c.yaw - (0.4f + 90.0f * kDeg)) / kDeg);
        // looking over the shoulder (60 degrees for half a second) and back: the chest moves less than the head and
        // comes back
        ChestYaw d;
        d.step(0, 0, 0, dt);
        float most = 0;
        for (int i = 0; i < 36; i++) most = std::max(most, std::fabs(d.step(60.0f * kDeg, 0, 0, dt)));
        for (int i = 0; i < 72 * 4; i++) d.step(0, 0, 0, dt);
        check(most < 40.0f * kDeg && std::fabs(d.yaw) < 2.0f * kDeg,
              "a look over the shoulder: the chest turns less than the head and comes back", most / kDeg);
        // the hands held out ahead and to his right (the head ahead): the chest between the two
        ChestYaw e;
        e.step(0, 0, 0, dt);
        for (int i = 0; i < 72 * 5; i++) e.step(0, 0.35f, -0.35f, dt);  // right 35 cm, forward 35 cm
        check(e.yaw < -15.0f * kDeg && e.yaw > -35.0f * kDeg, "hands out ahead to the right: the chest between head and hands",
              e.yaw / kDeg);
        // hands behind him say nothing
        ChestYaw g;
        g.step(0, 0, 0, dt);
        for (int i = 0; i < 72 * 3; i++) g.step(0, 0.3f, 0.4f, dt);
        check(std::fabs(g.yaw) < 1e-3f, "hands behind the head's way: no pull", g.yaw / kDeg);
        // turning round and round (two turns in 8 s): no jump at +-180, always within 35 of the head
        ChestYaw r;
        float jump = 0, off = 0, last = r.step(3.0f, 0, 0, dt);
        for (int i = 1; i < 72 * 8; i++) {
            const float head = wrapf(3.0f + 4.0f * 3.14159265f * i / (72.0f * 8.0f));
            const float y = r.step(head, 0.0f, -0.4f * 0, dt);
            jump = std::max(jump, std::fabs(wrapf(y - last)));
            off = std::max(off, std::fabs(wrapf(head - y)));
            last = y;
        }
        check(jump < 3.0f * kDeg && off <= 35.0f * kDeg + 1e-4f, "turning round and round: no jump through 180 deg",
              jump / kDeg);
        // looking straight down (the yaw given by level_yaw): a NaN head yaw changes nothing
        const float before = r.yaw;
        check(r.step(NAN, 0, 0, dt) == before && std::isfinite(r.step(0.1f, NAN, NAN, dt)), "NaN in: no NaN out");
        r.reset();
        check(!r.known && std::fabs(r.step(-1.0f, 0, 0, dt) + 1.0f) < 1e-6f, "reset: begins at the head again");
    }

    std::printf("%s: %d of %d failed\n", g_bad == 0 ? "ALL PASS" : "FAILED", g_bad, g_cases);
    return g_bad == 0 ? 0 : 1;
}
