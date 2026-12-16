// SPDX-License-Identifier: GPL-3.0-or-later
// 0.6.3: web_strand.h (the strand in both eyes, the pull) and sound_feel.h (a blow told from music), on the PC.
#include <cstdio>
#include <vector>

#include "audio/sound_feel.h"
#include "vr/web_strand.h"
#include "vr/web_swing.h"

using namespace tvr;
using quest::Vec3;
static int g_bad = 0;
#define CHECK(c, ...) do { if (!(c)) { g_bad++; std::printf("FAIL %s:%d ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

// where a point of the room is in an eye's clip space, the plain way
static void plain(const Vec3& p, const quest::Pose& eye, const float f[4], float out[2]) {
    const Vec3 c = quest::rotate(quest::conjugate(eye.orientation), p - eye.position);
    const float tl = std::tan(f[0]), tr = std::tan(f[1]), tu = std::tan(f[2]), td = std::tan(f[3]);
    out[0] = (2 * c.x / -c.z - (tr + tl)) / (tr - tl);
    out[1] = (2 * c.y / -c.z - (tu + td)) / (tu - td);
}

// 0.6.4 Physics swinging: the web itself (web_swing.h)
static void ropes() {
    const Vec3 hand{0.3f, 1.2f, -0.3f};
    const double dt = 1.0 / 72.0;
    const auto fly = [&](WebRope& r, double& now, const RayAnswer* a, int answer_frame) {
        RopeEvents got;
        for (int i = 0; i < 72; i++, now += dt) {
            if (a != nullptr && i == answer_frame) r.answer(*a);
            const RopeEvents ev = r.step(hand, now);
            got.caught |= ev.caught;
            got.missed |= ev.missed;
            if (got.caught || got.missed) break;
        }
        return got;
    };
    const Vec3 up_ahead = Vec3{0.1f, 0.8f, -1.0f};
    // a wall 20 m along: it catches there, no sooner than it flies there, and the strand ends on it
    RayAnswer wall;
    wall.hit = true, wall.dist = 20, wall.seen = 12;
    double now = 5;
    WebRope r;
    r.shoot(hand, up_ahead, 0, now);
    CHECK(r.live() && !r.holding(), "a shot web is out, and holds nothing yet");
    const double shot = now;
    RopeEvents ev = fly(r, now, &wall, 3);
    CHECK(ev.caught && r.holding() && r.surface, "a wall 20 m along: caught");
    CHECK(now - shot > 20.0 / kWebSpeed - 0.02 && now - shot < 20.0 / kWebSpeed + 0.04, "it flies there at its speed: %.3f s", now - shot);
    CHECK(std::fabs(quest::length(r.end() - hand) - 20) < 0.01f, "its end on the wall");
    WebStrand s = r.strand(hand, now);
    CHECK(s.on && quest::length(s.to - r.end()) < 1e-4f && quest::length(s.from - hand) < 1e-4f && s.alpha == 1, "the strand from the wrist to its end");
    // held, it never shortens: the hand nearer leaves it slack, further pays it out
    const float at_catch = r.length;
    r.step(hand + up_ahead * 0.5f, now += dt);
    CHECK(r.length >= at_catch - 1e-4f, "a held web is not taken in by the hand coming nearer");
    CHECK(r.strand(hand + up_ahead * 0.5f, now).slack > 0.3f, "... it hangs slack: %.2f", r.strand(hand + up_ahead * 0.5f, now).slack);
    // the room moves past it: its end stays where the world has it
    const Vec3 moved{-3, 0.5f, 4};
    r.place(r.origin + moved, r.dir * r.target);
    CHECK(std::fabs(quest::length(r.end() - (hand + up_ahead * (20 / quest::length(up_ahead)) + moved))) < 0.01f, "carried with the world");
    r.swing();
    r.step(hand, now += dt);
    CHECK(r.state == RopeState::kSwinging && r.strand(hand, now).slack == 0, "swinging: taut");
    r.let_go(now);
    CHECK(!r.live() && r.strand(hand, now + 0.1).on, "let go: it drops away");
    for (int i = 0; i < 40; i++) r.step(hand, now += dt);
    CHECK(r.state == RopeState::kNone && !r.strand(hand, now).on, "... and is gone");

    // nothing met: Anywhere holds in the air at its reach, steep enough to hang from; Buildings only falls away
    RayAnswer sky;
    sky.seen = 12;
    for (int attach = 0; attach < 2; attach++) {
        for (int told = 0; told < 2; told++) {  // (the depth's word, or none ever)
            WebRope a;
            now += 1;
            a.shoot(hand, Vec3{0, 0.02f, -1}, attach, now);
            const RopeEvents e = fly(a, now, told ? &sky : nullptr, 2);
            if (attach == 0) {
                CHECK(e.caught && !a.surface && std::fabs(a.target - kAirReach) < 1e-3f && a.dir.y >= kAirLeastUp - 1e-3f,
                      "anywhere: holds in the air (told %d, up %.2f)", told, a.dir.y);
            } else {
                CHECK(e.missed && !e.caught && !a.holding(), "buildings only: falls away (told %d)", told);
                a.swing();
                CHECK(a.state != RopeState::kSwinging, "a web that fell away cannot be swung on");
            }
        }
    }
    // buildings only with a building in the way: held; a hit nearer than the hand's own wall: not
    WebRope b;
    b.shoot(hand, up_ahead, 1, now += 1);
    CHECK(fly(b, now, &wall, 2).caught && b.surface, "buildings only: a building holds it");
    RayAnswer close = wall;
    close.dist = 0.6f;
    b.shoot(hand, up_ahead, 1, now += 1);
    CHECK(fly(b, now, &close, 2).missed, "the wall at his hand is no hold");

    // both hands at once, each its own web; both eyes see each from its wrist (the strand is the room's: build_strand)
    const float fov[2][4] = {{-0.94f, 0.70f, 0.80f, -0.90f}, {-0.70f, 0.94f, 0.80f, -0.90f}};
    const Vec3 hands[2] = {{-0.3f, 1.2f, -0.35f}, {0.3f, 1.25f, -0.35f}};
    WebRope two[2];
    now += 1;
    for (int h = 0; h < 2; h++) two[h].shoot(hands[h], Vec3{h == 0 ? -0.2f : 0.2f, 0.6f, -1}, 0, now);
    for (int i = 0; i < 40; i++) {
        now += dt;
        for (int h = 0; h < 2; h++) {
            if (i == 3) two[h].answer(wall);
            two[h].step(hands[h], now);
            const WebStrand st = two[h].strand(hands[h], now);
            if (i < 1) continue;
            CHECK(st.on, "hand %d frame %d: a strand", h, i);
            for (int e = 0; e < 2; e++) {
                quest::Pose eye;
                eye.position = Vec3{e == 0 ? -0.032f : 0.032f, 1.6f, 0};
                StrandVertex v[kStrandVertices];
                const int n = build_strand(st, eye, fov[e], 1760, v);
                CHECK(n == kStrandVertices, "hand %d eye %d frame %d: %d corners", h, e, i, n);
                float want[2];
                plain(hands[h], eye, fov[e], want);
                for (int k = 0; k < 2; k++) {
                    const float at = (v[0].clip[k] + v[1].clip[k]) / (v[0].clip[3] + v[1].clip[3]);
                    CHECK(std::fabs(at - want[k]) < 3e-3f, "hand %d eye %d frame %d: leaves the wrist at %.4f, should be %.4f", h, e, i, at, want[k]);
                }
            }
        }
    }
    CHECK(two[0].holding() && two[1].holding(), "both webs hold");

    // what the game's swing may hang from: above him, near enough
    const float me[3] = {1000, 2000, 3000};
    const float above[3] = {1000, 4000, 5000}, below[3] = {1000, 4000, 2500}, far_off[3] = {1000, 9000, 5000}, bad[3] = {NAN, 0, 0};
    CHECK(anchor_for_game(above, me, 2, 1, 100), "20 m ahead and 20 m up: yes");
    CHECK(!anchor_for_game(below, me, 2, 1, 100), "below him: no");
    CHECK(!anchor_for_game(far_off, me, 2, 1, 100), "70 m away: no");
    CHECK(!anchor_for_game(bad, me, 2, 1, 100), "not a number: no");

    // swinging: a rope loose by a metre hangs, a jerk quivers in it and dies away, standing keeps the web
    {
        WebRope s;
        double t = 900;
        s.shoot(hand, up_ahead, 0, t);
        RayAnswer near_wall;
        near_wall.seen = 12, near_wall.hit = true, near_wall.dist = 20;
        fly(s, t, &near_wall, 2);
        s.swing();
        CHECK(s.state == RopeState::kSwinging && s.strand(hand, t).slack == 0, "taut: straight");
        s.loose = 1;
        CHECK(s.strand(hand, t).slack > 1.5f, "a metre loose: it hangs, %.2f", s.strand(hand, t).slack);
        s.loose = 0;
        s.tug_at = t, s.tug = 1;
        float most = 0;
        for (int k = 0; k < 20; k++) most = std::max(most, std::fabs(s.strand(hand, t + 0.01 * k).slack));
        CHECK(most > 0.02f && most < 0.06f && std::fabs(s.strand(hand, t + 0.7).slack) < 1e-6f, "a jerk quivers, %.3f, and is still", most);
        s.stand();
        CHECK(s.state == RopeState::kHeld && s.live(), "on his feet the web still holds");
    }
}

int main() {
    const float fov[2][4] = {{-0.94f, 0.70f, 0.80f, -0.90f}, {-0.70f, 0.94f, 0.80f, -0.90f}};
    quest::Pose eye[2];
    eye[0].position = Vec3{-0.032f, 1.6f, 0};
    eye[1].position = Vec3{0.032f, 1.6f, 0};
    WebStrand w;
    w.on = true;
    w.from = Vec3{0.25f, 1.2f, -0.35f};
    w.to = Vec3{6, 14, -30};
    StrandVertex v[2][kStrandVertices];
    for (int e = 0; e < 2; e++) {
        const int n = build_strand(w, eye[e], fov[e], 1760, v[e]);
        CHECK(n == kStrandVertices, "eye %d: %d corners", e, n);
        // both ends exactly where that eye sees the wrist and the anchor (the middle of the ribbon's two corners)
        const Vec3 ends[2] = {w.from, w.to};
        for (int k = 0; k < 2; k++) {
            const StrandVertex& a = v[e][k == 0 ? 0 : n - 2];
            const StrandVertex& b = v[e][k == 0 ? 1 : n - 1];
            float want[2];
            plain(ends[k], eye[e], fov[e], want);
            for (int i = 0; i < 2; i++) {
                const float at = (a.clip[i] + b.clip[i]) / (a.clip[3] + b.clip[3]);
                CHECK(std::fabs(at - want[i]) < 2e-3f, "eye %d end %d axis %d: %.4f, should be %.4f", e, k, i, at, want[i]);
            }
        }
        // never thinner than a pixel and a half, even 30 m off
        for (int i = 0; i < n; i += 2) {
            const float dx = v[e][i].clip[0] / v[e][i].clip[3] - v[e][i + 1].clip[0] / v[e][i + 1].clip[3];
            const float dy = v[e][i].clip[1] / v[e][i].clip[3] - v[e][i + 1].clip[1] / v[e][i + 1].clip[3];
            CHECK(std::hypot(dx * 840, dy * 880) > 1.2f, "eye %d: %.2f pixels wide at %d", e, std::hypot(dx * 840, dy * 880), i);
            CHECK(v[e][i].clip[3] > 0, "behind the eye");
        }
    }
    // the near end sits further apart in the two eyes than the far end: it has depth
    float nl[2], nr[2], fl[2], fr[2];
    plain(w.from, eye[0], fov[0], nl); plain(w.from, eye[1], fov[1], nr);
    plain(w.to, eye[0], fov[0], fl); plain(w.to, eye[1], fov[1], fr);
    const int last = kStrandVertices - 1;
    const float near_gap = v[0][0].clip[0] / v[0][0].clip[3] - v[1][0].clip[0] / v[1][0].clip[3];
    const float far_gap = v[0][last].clip[0] / v[0][last].clip[3] - v[1][last].clip[0] / v[1][last].clip[3];
    CHECK(near_gap - far_gap > 0.05f, "no depth: %.3f near, %.3f far", near_gap, far_gap);
    // the hand behind the eye, the web going forward past it: no corner behind, nothing not finite
    w.from = Vec3{0.2f, 1.3f, 0.3f};
    int n = build_strand(w, eye[0], fov[0], 1760, v[0]);
    CHECK(n > 0, "a hand behind the eye: nothing drawn");
    for (int i = 0; i < n; i++) {
        for (float c : v[0][i].clip) CHECK(std::isfinite(c), "not finite");
        CHECK(v[0][i].clip[3] > 0, "a corner behind the eye");
    }
    w.to = Vec3{0, 2, 20};
    CHECK(build_strand(w, eye[0], fov[0], 1760, v[0]) == 0, "a web wholly behind is drawn");
    w.from = Vec3{0.25f, 1.2f, -0.35f}, w.to = Vec3{6, 14, -30}, w.out = 0.2f;
    n = build_strand(w, eye[0], fov[0], 1760, v[0]);
    CHECK(std::fabs(v[0][n - 1].along - 0.2f * quest::length(w.to - w.from)) < 0.05f, "a web a fifth out is %.2f m long", v[0][n - 1].along);

    // the pull: hanging still is light, the bottom of the arc strong, one tug as it goes taut
    WebTension t;
    int tugs = 0;
    for (int i = 0; i < 20; i++) tugs += t.step(1.0f, 2, 0) ? 1 : 0;
    const float still = t.amp;
    for (int i = 0; i < 20; i++) tugs += t.step(2.6f, 25, 0) ? 1 : 0;
    const float bottom = t.amp;
    CHECK(tugs == 1, "%d tugs", tugs);
    CHECK(still > 0.1f && still < 0.3f && bottom > 0.6f, "still %.2f, bottom %.2f", still, bottom);
    for (int i = 0; i < 20; i++) t.step(1.0f, 2, 2.0f);
    CHECK(t.amp > still + 0.25f, "hauling on it is not felt: %.2f against %.2f", t.amp, still);
    t.step(NAN, 1, 0);
    CHECK(std::isfinite(t.amp), "not finite");
    CHECK(wind_feel(0, 5, 0.1) < 0.01f && wind_feel(50, 10, 0.1) > 0.1f, "the wind");
    float c[5] = {9, 9, 9, 9, 9};
    web_hand_curls(WebHand::kShoot, c);
    CHECK(c[0] < 0.2f && c[1] < 0.1f && c[4] < 0.1f && c[2] > 0.8f && c[3] > 0.8f, "the thwip's fingers");
    web_hand_curls(WebHand::kHold, c);
    for (float x : c) CHECK(x >= 0.8f, "the hand does not grab the web");

    // the sound: music with its beat and voices are quiet after a moment; an explosion over them is felt
    const int rate = 44100;
    auto play = [&](bool boom) {
        SoundFeel f;
        f.format(rate, 2);
        float worst = 0, hit = 0;
        std::vector<std::int16_t> b(1024 * 2);
        std::uint32_t seed = 1;
        double lp = 0;
        for (int block = 0; block * 1024 < rate * 8; block++) {
            for (int i = 0; i < 1024; i++) {
                const double at = (block * 1024.0 + i) / rate;
                const double beat = std::fmod(at, 0.5);
                double x = 0.10 * std::sin(6.2832 * 220 * at) + 0.07 * std::sin(6.2832 * 523 * at);
                x += 0.07 * std::exp(-beat * 18) * std::sin(6.2832 * 70 * at);
                if (boom && at > 6.0) {
                    seed = seed * 1664525u + 1013904223u;
                    const double noise = static_cast<double>(seed >> 8) / 8388608.0 - 1.0;
                    lp += (noise - lp) * 0.02;
                    x += std::exp(-(at - 6.0) * 4) * (4.0 * lp + 0.5 * std::sin(6.2832 * 50 * at));
                }
                const auto s = static_cast<std::int16_t>(std::clamp(x, -1.0, 1.0) * 32000);
                b[i * 2] = b[i * 2 + 1] = s;
            }
            const float r = f.feed(b.data(), 1024);
            const double at = block * 1024.0 / rate;
            if (at > 2.0 && at < 5.9) worst = std::max(worst, r);
            if (at >= 5.9) hit = std::max(hit, r);
        }
        return std::pair<float, float>(worst, hit);
    };
    const auto [music, after] = play(false);
    const auto [music2, boom] = play(true);
    CHECK(music < 0.20f && after < 0.20f, "music alone is felt: %.2f, %.2f", music, after);
    CHECK(boom > 0.6f, "an explosion is not felt: %.2f", boom);
    ropes();
    std::printf("web_test: pull still %.2f, bottom %.2f; music %.2f, explosion %.2f: %s\n", still, bottom, music, boom,
                g_bad == 0 ? "all cases hold" : "FAILED");
    return g_bad != 0;
}
