// SPDX-License-Identifier: GPL-3.0-or-later
// 0.6.4: phone.h (Spider-Man's phone: its size, its body's triangles, where it is in the hand, when it is looked at) on
// the PC, without GL.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "vr/phone.h"

using namespace tvr;
using quest::Pose;
using quest::Quat;
using quest::Vec3;
static int g_bad = 0;
#define CHECK(c, ...) do { if (!(c)) { g_bad++; std::printf("FAIL %s:%d ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static Vec3 V(const float* p) { return Vec3{p[0], p[1], p[2]}; }
static Vec3 cross3(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
static float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static Quat axis_angle(Vec3 a, float rad) {
    const float s = std::sin(rad * 0.5f);
    return Quat{a.x * s, a.y * s, a.z * s, std::cos(rad * 0.5f)};
}

int main() {
    // 1. the size: the picture the game's shape, inside the glass, the phone a phone's shape
    for (float len : {0.10f, 0.15f, 0.18f, 0.30f, 0.60f}) {
        const PhoneSpec s = phone_spec(len);
        CHECK(std::fabs(s.length - len) < 1e-6f, "length %.2f -> %.3f", len, s.length);
        CHECK(std::fabs(s.screen_w / s.screen_h - 16.0f / 9.0f) < 1e-3f, "%.2f: the picture %.4f x %.4f is not 16:9", len,
              s.screen_w, s.screen_h);
        CHECK(s.screen_w < s.length - 2 * s.chamfer && s.screen_h < s.height - 2 * s.chamfer, "%.2f: the picture overhangs",
              len);
        CHECK(s.height / s.length > 0.40f && s.height / s.length < 0.55f, "%.2f: not a phone's shape", len);
        CHECK(s.thickness >= 0.007f && s.thickness <= 0.012f, "%.2f: %.4f thick", len, s.thickness);
    }
    {
        const PhoneSpec wide = phone_spec(0.18f, 2.2f);
        CHECK(std::fabs(wide.screen_w / wide.screen_h - 2.2f) < 1e-3f, "a wider game's picture keeps its shape");
        CHECK(wide.screen_w < wide.length, "a wider picture still fits");
        const PhoneSpec odd = phone_spec(NAN, NAN);
        CHECK(std::isfinite(odd.length) && std::isfinite(odd.screen_w) && odd.screen_w > 0.05f, "no number: the default");
        CHECK(phone_spec(5.0f).length <= 0.60f && phone_spec(0.01f).length >= 0.08f, "the length is clamped");
    }

    // 2. the body: every triangle turned out (counter-clockwise from where it faces), inside the phone's box (the camera
    // bump 2 mm out of the back), the back's parts drawn before the glass, one picture quad with its corners' uv
    const PhoneSpec s = phone_spec(0.18f);
    for (int left = 0; left < 2; left++) {
        std::vector<PhoneVertex> m;
        const int tris = build_phone_mesh(s, left == 1, m);
        CHECK(tris > 300 && static_cast<int>(m.size()) == tris * 3, "%d triangles, %zu vertices", tris, m.size());
        int wrong = 0, outside = 0, screen = 0, last_back = -1, first_front = 1 << 30;
        float module_x = 0;
        int module_n = 0;
        for (int i = 0; i + 2 < static_cast<int>(m.size()); i += 3) {
            const Vec3 a = V(m[i].pos), b = V(m[i + 1].pos), c = V(m[i + 2].pos);
            const Vec3 n = V(m[i].nrm) + V(m[i + 1].nrm) + V(m[i + 2].nrm);
            if (dot3(cross3(b - a, c - a), n) <= 0) wrong++;
            for (int k = 0; k < 3; k++) {
                const Vec3 p = V(m[i + k].pos);
                if (std::fabs(p.x) > s.length * 0.5f + 1e-5f || std::fabs(p.y) > s.height * 0.5f + 1e-5f ||
                    p.z > s.thickness * 0.5f + 0.0005f || p.z < -s.thickness * 0.5f - 0.0020f) {
                    outside++;
                }
                if (m[i + k].kind > 0.5f && m[i + k].kind < 1.5f) {
                    screen++;
                    CHECK(m[i + k].uv[0] >= 0 && m[i + k].uv[0] <= 1 && m[i + k].uv[1] >= 0 && m[i + k].uv[1] <= 1, "uv");
                    CHECK(std::fabs(std::fabs(p.x) - s.screen_w * 0.5f) < 1e-5f, "the picture's width");
                    // its top (v 0) is the phone's up
                    CHECK((m[i + k].uv[1] < 0.5f) == (p.y > 0), "the picture is upside down");
                }
                if (p.z < -s.thickness * 0.5f - 0.0010f) {
                    module_x += p.x;
                    module_n++;
                }
            }
            const float nz = n.z / std::max(1e-6f, quest::length(n));
            if (nz < -0.9f) last_back = i;
            if (nz > 0.9f) first_front = std::min(first_front, i);
        }
        CHECK(wrong == 0, "%d triangles face in", wrong);
        CHECK(outside == 0, "%d corners outside the phone", outside);
        CHECK(screen == 6, "the picture: %d corners", screen);
        CHECK(last_back < first_front, "the glass is drawn before the back (%d, %d)", last_back, first_front);
        CHECK(module_n > 0, "no camera on its back");
        // the cameras at the end away from the hand (the hand at its near end: the right hand's at +x)
        const float mx = module_n > 0 ? module_x / module_n : 0;
        CHECK(left == 1 ? mx > 0.02f : mx < -0.02f, "%s hand: the camera at x %.3f", left ? "left" : "right", mx);
    }

    // 3. in the hand: the grip of a controller held level, the fist's tube raised 40 degrees (as a hand holds one)
    for (int left = 0; left < 2; left++) {
        Pose grip;
        grip.position = Vec3{left ? -0.2f : 0.2f, 1.1f, -0.35f};
        grip.orientation = axis_angle(Vec3{1, 0, 0}, 0.70f);  // -Z (along the fist) raised 40 degrees
        const Pose ph = phone_hold_pose(grip, left == 1, s);
        const Vec3 n = quest::rotate(ph.orientation, Vec3{0, 0, 1});
        const Vec3 up = quest::rotate(ph.orientation, Vec3{0, 1, 0});
        const Vec3 along = quest::rotate(ph.orientation, Vec3{1, 0, 0});
        const Vec3 off = ph.position - grip.position;
        const float dist = quest::length(off);
        CHECK(dist > 0.04f && dist < 0.12f, "%s: the phone %.3f m from the grip", left ? "left" : "right", dist);
        CHECK(n.z > 0.5f, "%s: the glass does not face back to him (%.2f %.2f %.2f)", left ? "left" : "right", n.x, n.y, n.z);
        CHECK(up.y > 0.2f && up.z < 0, "%s: its top is not away and up (%.2f %.2f %.2f)", left ? "left" : "right", up.x,
              up.y, up.z);
        CHECK(std::fabs(along.x) > 0.99f, "%s: not held in landscape", left ? "left" : "right");
        CHECK(left ? off.x > 0.02f : off.x < -0.02f, "%s: the phone is not toward his middle (%.3f)",
              left ? "left" : "right", off.x);
        // its near edge rests on the fist: the bottom middle 3.5 .. 6 cm out of the grip, along the grip's up
        const Vec3 bottom = ph.position - up * (s.height * 0.5f);
        const Vec3 gy = quest::rotate(grip.orientation, Vec3{0, 1, 0});
        const float above = dot3(bottom - grip.position, gy);
        CHECK(above > 0.03f && above < 0.06f, "%s: its near edge %.3f m over the grip", left ? "left" : "right", above);
        // the glass pose: on its face
        const Pose glass = phone_glass_pose(ph, s);
        CHECK(std::fabs(dot3(glass.position - ph.position, n) - s.thickness * 0.5f) < 0.001f, "the glass's plane");

        // 4. looked at: eyes 35 cm before its glass, looking at it
        Pose head;
        head.position = ph.position + n * 0.35f;
        const Vec3 look = n * -1.0f;
        const float yaw = std::atan2(-look.x, -look.z);
        const float pitch = std::asin(std::clamp(look.y, -1.0f, 1.0f));
        head.orientation = quest::yaw_quat(yaw) * axis_angle(Vec3{1, 0, 0}, pitch);
        CHECK(phone_looked_at(ph, head), "%s: read face on, not looked at", left ? "left" : "right");
        Pose away = head;
        away.orientation = quest::yaw_quat(yaw + 1.6f) * axis_angle(Vec3{1, 0, 0}, pitch);
        CHECK(!phone_looked_at(ph, away), "looking away: looked at");
        Pose behind = head;
        behind.position = ph.position - n * 0.35f;
        behind.orientation = quest::yaw_quat(yaw + 3.14159f);
        CHECK(!phone_looked_at(ph, behind), "from behind: looked at");
        Pose far = head;
        far.position = ph.position + n * 1.2f;
        CHECK(!phone_looked_at(ph, far), "at arm's length and more: looked at");
        // at the hip (the glass down to the floor) it is not
        Pose hip = ph;
        hip.orientation = axis_angle(Vec3{1, 0, 0}, 1.5708f);
        CHECK(!phone_looked_at(hip, head), "turned away: looked at");
    }
    {
        // a held phone read at a natural slant: the eyes 50 cm over the hand, 15 cm behind, looking down at it
        Pose grip;
        grip.position = Vec3{0.15f, 1.15f, -0.30f};
        grip.orientation = axis_angle(Vec3{1, 0, 0}, 0.70f);
        const Pose ph = phone_hold_pose(grip, false, s);
        Pose head;
        head.position = Vec3{0.0f, 1.62f, -0.02f};
        const Vec3 d = ph.position - head.position;
        const float yaw = std::atan2(-d.x, -d.z);
        const float pitch = std::atan2(d.y, std::sqrt(d.x * d.x + d.z * d.z));
        head.orientation = quest::yaw_quat(yaw) * axis_angle(Vec3{1, 0, 0}, pitch);
        CHECK(phone_looked_at(ph, head), "a phone held before the chest and read: not looked at");
    }
    // 5. the touch: a fingertip over the picture within 12 mm of the glass is a touch at that pixel, from either hand's
    // phone at any turn; held until 20 mm off; off the picture, behind the phone or far through it, none
    {
        Pose grip;
        grip.position = Vec3{0.15f, 1.15f, -0.30f};
        grip.orientation = axis_angle(Vec3{0, 1, 0}, 0.4f) * axis_angle(Vec3{1, 0, 0}, 0.70f);
        for (int left = 0; left < 2; left++) {
            const Pose ph = phone_hold_pose(grip, left == 1, s);
            const Pose glass = phone_glass_pose(ph, s);
            const Vec3 ax = quest::rotate(glass.orientation, Vec3{1, 0, 0});
            const Vec3 ay = quest::rotate(glass.orientation, Vec3{0, 1, 0});
            const Vec3 n = quest::rotate(glass.orientation, Vec3{0, 0, 1});
            // the pixel (u, v) of the picture (from its top left) at a height over the glass
            const auto at = [&](float u, float v, float over) {
                return glass.position + ax * ((u - 0.5f) * s.screen_w) + ay * ((0.5f - v) * s.screen_h) + n * over;
            };
            const float us[] = {0.02f, 0.25f, 0.5f, 0.81f, 0.98f}, vs[] = {0.03f, 0.4f, 0.5f, 0.77f, 0.97f};
            int bad = 0;
            for (float u : us) {
                for (float v : vs) {
                    const PhoneTouch t = phone_touch(glass, s, at(u, v, 0.008f), false);
                    if (!t.down || !t.over || std::fabs(t.u - u) > 1e-3f || std::fabs(t.v - v) > 1e-3f) bad++;
                    // the pixel of a 1280 x 720 picture
                    const int px = static_cast<int>(t.u * 1279.0f + 0.5f), py = static_cast<int>(t.v * 719.0f + 0.5f);
                    if (std::abs(px - static_cast<int>(u * 1279.0f + 0.5f)) > 1 ||
                        std::abs(py - static_cast<int>(v * 719.0f + 0.5f)) > 1) {
                        bad++;
                    }
                }
            }
            CHECK(bad == 0, "%s hand: %d touches on the glass at the wrong pixel", left ? "left" : "right", bad);
            CHECK(phone_touch(glass, s, at(0.5f, 0.5f, 0.0115f), false).down, "11.5 mm over the glass: no touch");
            CHECK(!phone_touch(glass, s, at(0.5f, 0.5f, 0.013f), false).down, "13 mm over the glass: a touch");
            CHECK(phone_touch(glass, s, at(0.5f, 0.5f, 0.013f), true).down, "a touch let go at 13 mm (it holds to 20)");
            CHECK(!phone_touch(glass, s, at(0.5f, 0.5f, 0.021f), true).down, "a touch held at 21 mm");
            CHECK(phone_touch(glass, s, at(0.5f, 0.5f, -0.02f), false).down, "a finger 2 cm through the glass: no touch");
            CHECK(!phone_touch(glass, s, at(0.5f, 0.5f, -0.04f), false).over, "4 cm behind the glass: over it");
            CHECK(!phone_touch(glass, s, at(1.2f, 0.5f, 0.005f), false).down, "beside the picture: a touch");
            CHECK(!phone_touch(glass, s, at(0.5f, -0.2f, 0.005f), false).down, "above the picture: a touch");
            const PhoneTouch near = phone_touch(glass, s, at(0.3f, 0.6f, 0.03f), false);
            CHECK(near.over && !near.down && std::fabs(near.depth - 0.03f) < 1e-4f, "3 cm over: near, not down");
            CHECK(!phone_touch(glass, s, Vec3{NAN, 0, 0}, false).over, "no number: a touch");
        }
    }

    // 6. the holding hand's stick: one press at a push, again after 0.45 s held, then every 0.12 s; a stick held as it
    // began says nothing until the centre
    {
        StickNav nav;
        double t = 0;
        int presses = 0, first = 0;
        for (int i = 0; i < 72; i++, t += 1.0 / 72) presses += nav.step(0, -0.9f, t) != 0 ? 1 : 0;
        CHECK(presses == 0, "a stick held as the phone woke pressed %d times", presses);
        nav.step(0, 0, t);
        t += 0.1;
        first = nav.step(0, -0.9f, t);
        CHECK(first == kPhoneNavDown, "down: %d", first);
        presses = 1;
        const double from = t;
        for (int i = 0; i < 72; i++) {
            t += 1.0 / 72;
            if (nav.step(0, -0.9f, t) != 0) presses++;
        }
        // 1 s held: the first, one at 0.45, then at 0.57, 0.69, 0.81, 0.93 (+- a frame)
        CHECK(presses >= 5 && presses <= 7, "1 s held down: %d presses (%.2f s)", presses, t - from);
        CHECK(nav.step(0, 0, t + 0.01) == 0, "the centre: a press");
        CHECK(nav.step(0.9f, 0.1f, t + 0.02) == kPhoneNavRight, "right");
        CHECK(nav.step(0, 0, t + 0.03) == 0 && nav.step(-0.8f, 0, t + 0.04) == kPhoneNavLeft, "left");
        CHECK(nav.step(0, 0, t + 0.05) == 0 && nav.step(0.1f, 0.7f, t + 0.06) == kPhoneNavUp, "up");
        CHECK(nav.step(0.0f, 0.5f, t + 0.07) == 0, "a press while held under the repeat time");
        CHECK(nav.step(NAN, NAN, t + 0.2) == 0, "no number: a press");
    }

    std::printf("phone_test: %d triangles in a %.0f cm phone, its picture %.1f x %.1f cm: %s\n",
                [&] { std::vector<PhoneVertex> m; return build_phone_mesh(s, false, m); }(), s.length * 100,
                s.screen_w * 100, s.screen_h * 100, g_bad == 0 ? "all cases hold" : "FAILED");
    return g_bad != 0;
}
