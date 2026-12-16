// SPDX-License-Identifier: GPL-3.0-or-later
// 0.6.3: his web as a strand from the player's own wrist to where it holds, in each eye (the owner: "the web needs to
// actually properly exit each hand"), the pose of the hand that shoots and then holds it, and the pull it gives. Pure
// functions (tests/web_test.cpp); overlay.cpp draws, tasm2vr.cpp fills.
#pragma once
#include <algorithm>
#include <cmath>

#include "xr.h"

namespace tvr {

struct WebStrand {
    bool on = false;
    quest::Vec3 from, to;     // tracking, metres: the web shooter under the wrist, and the far end
    float out = 1;            // how much of it has flown out, 0..1
    float alpha = 1;
    float slack = 0;          // metres it hangs at its middle (taut while he swings on it)
};

// A corner of the strand's ribbon: clip space, metres ahead of the eye, across (-1..1), metres along, how solid.
struct StrandVertex {
    float clip[4];
    float ahead, across, along, alpha;
};
constexpr int kStrandSteps = 32;
constexpr int kStrandVertices = (kStrandSteps + 1) * 2;  // a triangle strip

// The strand seen by one eye (its pose and fov: left, right, up, down, radians) in a picture `height` pixels tall: a
// ribbon facing the eye, 1.1 cm wide at the hand and never thinner than 1.6 pixels far off. 0: nothing to draw.
inline int build_strand(const WebStrand& w, const quest::Pose& eye, const float fov[4], int height, StrandVertex* v) {
    using quest::Vec3;
    if (!w.on || !(w.out > 0.001f) || !(w.alpha > 0.01f) || height < 1) return 0;
    const Vec3 all = w.to - w.from;
    const float len = quest::length(all);
    if (!std::isfinite(len) || len < 0.05f || len > 400.0f) return 0;
    const quest::Quat inv = quest::conjugate(eye.orientation);
    const float tl = std::tan(fov[0]), tr = std::tan(fov[1]), tu = std::tan(fov[2]), td = std::tan(fov[3]);
    if (!(tr - tl > 0.01f) || !(tu - td > 0.01f)) return 0;
    constexpr float kNear = 0.04f;
    const float pixel = (tu - td) / static_cast<float>(height);  // a pixel's size, a metre ahead
    Vec3 p[kStrandSteps + 1];
    float at[kStrandSteps + 1];
    for (int i = 0; i <= kStrandSteps; i++) {
        const float s = static_cast<float>(i) / kStrandSteps;
        const float u = w.out * s * s;  // (closer together at the hand, where the eye sees them)
        at[i] = u * len;
        p[i] = w.from + all * u - Vec3{0, w.slack * 4.0f * u * (1.0f - u), 0};
        p[i] = quest::rotate(inv, p[i] - eye.position);  // the eye looks along -z
    }
    int n = 0;
    for (int i = 0; i <= kStrandSteps; i++) {
        Vec3 c = p[i];
        // a piece behind the eye: its point slid along to the near plane (or the strand wholly behind: none of it)
        if (-c.z < kNear) {
            int k = i;
            while (k <= kStrandSteps && -p[k].z < kNear) k++;
            if (k > kStrandSteps) {
                k = i;
                while (k >= 0 && -p[k].z < kNear) k--;
                if (k < 0) return 0;
            }
            const float f = (-kNear - p[k].z) / (c.z - p[k].z);
            c = p[k] + (c - p[k]) * f;
        }
        const Vec3 along = (i < kStrandSteps ? p[i + 1] : p[i]) - (i > 0 ? p[i - 1] : p[i]);
        Vec3 side{along.y * -c.z - along.z * -c.y, along.z * -c.x - along.x * -c.z, along.x * -c.y - along.y * -c.x};
        const float sl = quest::length(side);
        side = sl > 1e-6f ? side * (1.0f / sl) : Vec3{1, 0, 0};
        const float ahead = std::max(-c.z, kNear);
        const float half = std::max(0.0055f, 0.8f * pixel * ahead);
        for (int s = -1; s <= 1; s += 2) {
            const Vec3 q = c + side * (half * static_cast<float>(s));
            const float z = std::max(-q.z, kNear * 0.5f);
            StrandVertex& o = v[n++];
            o.clip[0] = (2.0f * q.x - (tr + tl) * z) / (tr - tl);
            o.clip[1] = (2.0f * q.y - (tu + td) * z) / (tu - td);
            o.clip[2] = 0;
            o.clip[3] = z;
            o.ahead = ahead;
            o.across = static_cast<float>(s);
            o.along = at[i];
            o.alpha = w.alpha;
        }
    }
    return n;
}

// The web-shooting hand's fingers (thumb, first, middle, ring, little; 0 straight, 1 a fist): the thwip while the web is
// on its way, then closed round it once it holds.
enum class WebHand { kNone, kShoot, kHold };
inline void web_hand_curls(WebHand k, float curl[5]) {
    static constexpr float kShootCurl[5] = {0.05f, 0.0f, 0.95f, 0.95f, 0.0f};
    static constexpr float kHoldCurl[5] = {0.80f, 0.92f, 0.95f, 0.95f, 0.92f};
    if (k == WebHand::kNone) return;
    for (int i = 0; i < 5; i++) curl[i] = k == WebHand::kShoot ? kShootCurl[i] : kHoldCurl[i];
}

// How hard the web pulls the hand that holds it, 0..1 (the owner's GameCube Spider-Man 2 VR, web-swing.lua feel_tension):
// |a + g| / g, what hangs on it in his weights (1 hanging still, most at the bottom of the arc and in fast turns), his
// speed a little; and the player's own pull on it (their hand drawn back, m/s).
struct WebTension {
    float amp = 0;
    bool taut = false;       // it has gone taut (the tug is felt once)
    int frames = 0;
    void clear() { *this = WebTension{}; }
    // a frame held; `weights` |a + g| / g, `speed` his m/s. True on the frame it goes taut.
    bool step(float weights, float speed, float hand_pull) {
        frames++;
        if (!std::isfinite(weights) || !std::isfinite(speed)) return false;
        float want = 0.12f + 0.30f * (weights - 0.8f) + std::min(0.12f, speed * 0.004f);
        want = std::clamp(want, 0.06f, 0.9f) + 0.35f * std::clamp(hand_pull / 2.0f, 0.0f, 1.0f);
        amp = amp * 0.6f + std::min(want, 1.0f) * 0.4f;
        if (taut || weights <= 1.15f || frames <= 3) return false;
        return taut = true;
    }
};
// The grain of a web under load: the pull's strength over time (a line creaking, not a motor).
inline float web_grain(double t) {
    return 0.80f + 0.14f * static_cast<float>(std::sin(t * 6.2831853 * 13.0)) +
           0.06f * static_cast<float>(std::sin(t * 6.2831853 * 5.3));
}
// The wind of a fast dive (m/s down or level), both hands.
inline float wind_feel(float fall, float level, double t) {
    const float v = std::sqrt(fall * fall + 0.25f * level * level);
    const float a = 0.22f * std::clamp((v - 14.0f) / 36.0f, 0.0f, 1.0f);
    return a * (0.75f + 0.25f * static_cast<float>(std::sin(t * 6.2831853 * 9.0)));
}
}  // namespace tvr
