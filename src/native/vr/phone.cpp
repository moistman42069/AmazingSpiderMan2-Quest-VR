// SPDX-License-Identifier: GPL-3.0-or-later
#include "vr/phone.h"

#ifndef TVR_PHONE_NO_GL  // (tests/phone_test.cpp builds the mesh and the hold on the PC without GL)
#include <EGL/egl.h>
#include <GLES3/gl32.h>

#include <cstddef>
#include <cstring>

#include "core/log.h"
#include "core/mat.h"
#endif

#include <algorithm>
#include <cmath>

namespace tvr {
namespace {

using quest::Pose;
using quest::Quat;
using quest::Vec3;

constexpr float kPi = 3.14159265358979f;

Vec3 cross3(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 unit(Vec3 a) {
    const float l = quest::length(a);
    return l > 1e-9f ? a * (1.0f / l) : Vec3{0, 0, 1};
}

struct Rgb {
    float r, g, b;
};

// Colours (an original look, as the GameCube port's: a graphite metal frame, black glass, a dark glass back with a red
// web emblem).
constexpr Rgb kMetal{0.50f, 0.52f, 0.58f};
constexpr Rgb kFrontGlass{0.025f, 0.027f, 0.035f};
constexpr Rgb kBackTop{0.20f, 0.22f, 0.27f};
constexpr Rgb kBackBottom{0.08f, 0.09f, 0.12f};
constexpr Rgb kModule{0.11f, 0.12f, 0.15f};
constexpr Rgb kModuleSide{0.30f, 0.32f, 0.38f};
constexpr Rgb kLensRing{0.55f, 0.58f, 0.66f};
constexpr Rgb kLensGlass{0.02f, 0.03f, 0.07f};
constexpr Rgb kLensShine{0.30f, 0.40f, 0.70f};
constexpr Rgb kFlash{0.98f, 0.92f, 0.78f};
constexpr Rgb kEmblem{0.80f, 0.12f, 0.18f};
constexpr Rgb kFrontCamRing{0.10f, 0.11f, 0.14f};
constexpr Rgb kFrontCamHole{0.0f, 0.0f, 0.01f};

constexpr float kPaint = 0, kScreen = 1, kGlass = 2, kMetalKind = 3;

struct Mesh {
    std::vector<PhoneVertex>& out;
    int tris = 0;

    PhoneVertex v(Vec3 p, Vec3 n, Rgb c, float kind, float u = 0, float vv = 0) const {
        PhoneVertex o{};
        o.pos[0] = p.x, o.pos[1] = p.y, o.pos[2] = p.z;
        o.nrm[0] = n.x, o.nrm[1] = n.y, o.nrm[2] = n.z;
        o.col[0] = c.r, o.col[1] = c.g, o.col[2] = c.b, o.col[3] = 1.0f;
        o.uv[0] = u, o.uv[1] = vv;
        o.kind = kind;
        return o;
    }
    // A triangle, turned so that it is counter-clockwise seen from where its vertices' normals point.
    void tri(PhoneVertex a, PhoneVertex b, PhoneVertex c) {
        const Vec3 pa{a.pos[0], a.pos[1], a.pos[2]}, pb{b.pos[0], b.pos[1], b.pos[2]}, pc{c.pos[0], c.pos[1], c.pos[2]};
        const Vec3 g = cross3(pb - pa, pc - pa);
        const Vec3 n{a.nrm[0] + b.nrm[0] + c.nrm[0], a.nrm[1] + b.nrm[1] + c.nrm[1], a.nrm[2] + b.nrm[2] + c.nrm[2]};
        if (quest::length(g) < 1e-12f) return;  // (no area)
        out.push_back(a);
        if (dot3(g, n) >= 0) {
            out.push_back(b);
            out.push_back(c);
        } else {
            out.push_back(c);
            out.push_back(b);
        }
        tris++;
    }
    void quad(PhoneVertex a, PhoneVertex b, PhoneVertex c, PhoneVertex d) {
        tri(a, b, c);
        tri(a, c, d);
    }
};

// A rounded rectangle's outline (half sizes a, b, corner r; nc steps a corner), counter-clockwise seen from +z, with
// each point's outward direction.
struct Outline {
    std::vector<float> x, y, nx, ny;
};
Outline rounded(float cx, float cy, float a, float b, float r, int nc) {
    r = std::clamp(r, 0.0f, std::min(a, b));
    Outline o;
    const float ccx[4] = {a - r, -a + r, -a + r, a - r};
    const float ccy[4] = {b - r, b - r, -b + r, -b + r};
    for (int k = 0; k < 4; k++) {
        for (int i = 0; i <= nc; i++) {
            const float t = (static_cast<float>(k) + static_cast<float>(i) / static_cast<float>(nc)) * 0.5f * kPi;
            const float c = std::cos(t), s = std::sin(t);
            o.x.push_back(cx + ccx[k] + c * r);
            o.y.push_back(cy + ccy[k] + s * r);
            o.nx.push_back(c);
            o.ny.push_back(s);
        }
    }
    return o;
}

// A flat face over an outline (convex), inset by `in`, at height z, facing `nz` (+1 / -1); its colour from top to bottom.
void face(Mesh& m, const Outline& o, float in, float z, float nz, Rgb top, Rgb bottom, float ymin, float ymax,
          float kind) {
    const Vec3 n{0, 0, nz};
    const auto col = [&](float y) {
        const float t = ymax > ymin ? std::clamp((ymax - y) / (ymax - ymin), 0.0f, 1.0f) : 0.0f;
        return Rgb{top.r + (bottom.r - top.r) * t, top.g + (bottom.g - top.g) * t, top.b + (bottom.b - top.b) * t};
    };
    float cx = 0, cy = 0;
    const int count = static_cast<int>(o.x.size());
    for (int i = 0; i < count; i++) cx += o.x[i], cy += o.y[i];
    cx /= static_cast<float>(count), cy /= static_cast<float>(count);
    const PhoneVertex c = m.v({cx, cy, z}, n, col(cy), kind);
    for (int i = 0; i < count; i++) {
        const int j = (i + 1) % count;
        const float xi = o.x[i] - o.nx[i] * in, yi = o.y[i] - o.ny[i] * in;
        const float xj = o.x[j] - o.nx[j] * in, yj = o.y[j] - o.ny[j] * in;
        m.tri(c, m.v({xi, yi, z}, n, col(yi), kind), m.v({xj, yj, z}, n, col(yj), kind));
    }
}

// The band round an outline from z0 to z1 (the sides of a raised piece), facing out.
void band(Mesh& m, const Outline& o, float z0, float z1, Rgb c, float kind) {
    const int count = static_cast<int>(o.x.size());
    for (int i = 0; i < count; i++) {
        const int j = (i + 1) % count;
        const Vec3 ni{o.nx[i], o.ny[i], 0}, nj{o.nx[j], o.ny[j], 0};
        m.quad(m.v({o.x[i], o.y[i], z0}, ni, c, kind), m.v({o.x[j], o.y[j], z0}, nj, c, kind),
               m.v({o.x[j], o.y[j], z1}, nj, c, kind), m.v({o.x[i], o.y[i], z1}, ni, c, kind));
    }
}

// A disc (or a ring from r0 out to r1) at height z facing nz.
void disc(Mesh& m, float cx, float cy, float z, float nz, float r0, float r1, int seg, Rgb c, float kind) {
    const Vec3 n{0, 0, nz};
    for (int i = 0; i < seg; i++) {
        const float a0 = 2.0f * kPi * static_cast<float>(i) / static_cast<float>(seg);
        const float a1 = 2.0f * kPi * static_cast<float>(i + 1) / static_cast<float>(seg);
        const Vec3 o0{cx + std::cos(a0) * r1, cy + std::sin(a0) * r1, z}, o1{cx + std::cos(a1) * r1, cy + std::sin(a1) * r1, z};
        if (r0 <= 0) {
            m.tri(m.v({cx, cy, z}, n, c, kind), m.v(o0, n, c, kind), m.v(o1, n, c, kind));
        } else {
            const Vec3 i0{cx + std::cos(a0) * r0, cy + std::sin(a0) * r0, z}, i1{cx + std::cos(a1) * r0, cy + std::sin(a1) * r0, z};
            m.quad(m.v(i0, n, c, kind), m.v(o0, n, c, kind), m.v(o1, n, c, kind), m.v(i1, n, c, kind));
        }
    }
}

}  // namespace

PhoneSpec phone_spec(float length, float aspect) {
    PhoneSpec s;
    aspect = std::isfinite(aspect) ? std::clamp(aspect, 1.0f, 2.6f) : 16.0f / 9.0f;
    s.length = std::isfinite(length) ? std::clamp(length, 0.08f, 0.60f) : 0.17f;
    s.height = s.length * 0.47f;
    s.thickness = std::clamp(s.length * 0.05f, 0.007f, 0.012f);
    s.corner = s.height * 0.125f;
    s.chamfer = s.thickness * 0.28f;
    s.bezel = s.height * 0.024f;
    // the glass inside the chamfer and the bezel; the picture as tall as it, clear of the glass's round corners
    const float glass_w = s.length - 2.0f * (s.chamfer + s.bezel);
    const float glass_h = s.height - 2.0f * (s.chamfer + s.bezel);
    s.screen_h = glass_h;
    s.screen_w = s.screen_h * aspect;
    const float room = glass_w - 2.0f * std::max(0.0f, s.corner - s.chamfer);
    if (s.screen_w > room) {
        s.screen_w = room;
        s.screen_h = s.screen_w / aspect;
    }
    return s;
}

int build_phone_mesh(const PhoneSpec& s, bool left, std::vector<PhoneVertex>& out) {
    out.clear();
    Mesh m{out};
    const float a = s.length * 0.5f, b = s.height * 0.5f, t = s.thickness * 0.5f, e = s.chamfer;
    const float far_end = left ? 1.0f : -1.0f;  // the end away from the holding hand: the cameras there
    const Outline body = rounded(0, 0, a, b, s.corner, 8);
    const float H = s.height;

    // 1. the back (seen from behind) and what is on it
    face(m, body, e, -t, -1, kBackTop, kBackBottom, -b, b, kGlass);
    {
        const float R = H * 0.17f, w = H * 0.012f, z = -t - 0.00008f;
        disc(m, 0, 0, z, -1, R - w, R, 40, kEmblem, kPaint);
        disc(m, 0, 0, z, -1, R * 0.63f - w * 0.8f, R * 0.63f, 8, kEmblem, kPaint);
        disc(m, 0, 0, z, -1, R * 0.33f - w * 0.8f, R * 0.33f, 8, kEmblem, kPaint);
        for (int i = 0; i < 8; i++) {
            const float an = static_cast<float>(i) * kPi / 4.0f + kPi / 8.0f;
            const float c = std::cos(an), sn = std::sin(an), hw = w * 0.4f;
            const Vec3 n{0, 0, -1};
            const Vec3 p0{c * R * 0.05f - sn * hw, sn * R * 0.05f + c * hw, z}, p1{c * R * 0.05f + sn * hw, sn * R * 0.05f - c * hw, z};
            const Vec3 p2{c * R + sn * hw, sn * R - c * hw, z}, p3{c * R - sn * hw, sn * R + c * hw, z};
            m.quad(m.v(p0, n, kEmblem, kPaint), m.v(p1, n, kEmblem, kPaint), m.v(p2, n, kEmblem, kPaint),
                   m.v(p3, n, kEmblem, kPaint));
        }
    }
    {
        // the camera module: raised 1.2 mm at the top of the far end, two lenses side by side, the flash beside it
        const float mw = H * 0.55f, mh = H * 0.34f, margin = H * 0.07f;
        const float cx = far_end * (a - margin - mw * 0.5f), cy = b - margin - mh * 0.5f;
        const float top = -t - 0.0012f;
        const Outline mod = rounded(cx, cy, mw * 0.5f, mh * 0.5f, mh * 0.3f, 6);
        band(m, mod, -t, top, kModuleSide, kMetalKind);
        face(m, mod, 0, top, -1, kModule, kModule, cy - mh, cy + mh, kGlass);
        for (int k = -1; k <= 1; k += 2) {
            const float lx = cx + static_cast<float>(k) * mw * 0.25f, lr = mh * 0.33f;
            disc(m, lx, cy, top - 0.0002f, -1, lr * 0.72f, lr, 28, kLensRing, kMetalKind);
            disc(m, lx, cy, top - 0.0003f, -1, 0, lr * 0.72f, 28, kLensGlass, kGlass);
            disc(m, lx - lr * 0.22f, cy + lr * 0.25f, top - 0.0004f, -1, 0, lr * 0.16f, 12, kLensShine, kPaint);
        }
        disc(m, cx - far_end * (mw * 0.5f + H * 0.07f), cy, -t - 0.0001f, -1, 0, H * 0.035f, 16, kFlash, kPaint);
    }

    // 2. the metal frame round the side, rounded into both faces
    {
        const int count = static_cast<int>(body.x.size());
        const float in[4] = {e, 0, 0, e};
        const float zz[4] = {-t, -t + e, t - e, t};
        const float tilt[4] = {-0.8f, 0, 0, 0.8f};
        for (int r = 0; r < 3; r++) {
            for (int i = 0; i < count; i++) {
                const int j = (i + 1) % count;
                const auto at = [&](int k, int ring) {
                    const float side = tilt[ring] == 0 ? 1.0f : 0.6f;
                    const Vec3 n = unit({body.nx[k] * side, body.ny[k] * side, tilt[ring]});
                    return m.v({body.x[k] - body.nx[k] * in[ring], body.y[k] - body.ny[k] * in[ring], zz[ring]}, n, kMetal,
                               kMetalKind);
                };
                m.quad(at(i, r), at(j, r), at(j, r + 1), at(i, r + 1));
            }
        }
    }

    // 3. the front glass, then the picture on it and the front camera in the bar at the far end
    face(m, body, e, t, 1, kFrontGlass, kFrontGlass, -b, b, kGlass);
    {
        const float sw = s.screen_w * 0.5f, sh = s.screen_h * 0.5f, z = t + 0.00015f;
        const Vec3 n{0, 0, 1};
        const Rgb white{1, 1, 1};
        m.quad(m.v({-sw, sh, z}, n, white, kScreen, 0, 0), m.v({sw, sh, z}, n, white, kScreen, 1, 0),
               m.v({sw, -sh, z}, n, white, kScreen, 1, 1), m.v({-sw, -sh, z}, n, white, kScreen, 0, 1));
        const float bar_mid = (sw + (a - e - s.bezel)) * 0.5f;
        const float cr = H * 0.028f;
        disc(m, far_end * bar_mid, 0, t + 0.0001f, 1, cr * 0.6f, cr, 20, kFrontCamRing, kGlass);
        disc(m, far_end * bar_mid, 0, t + 0.0001f, 1, 0, cr * 0.6f, 20, kFrontCamHole, kGlass);
    }
    return m.tris;
}

Pose phone_hold_pose(const Pose& grip, bool left, const PhoneSpec& s, float tilt_deg) {
    const float tilt = std::clamp(std::isfinite(tilt_deg) ? tilt_deg : 30.0f, 0.0f, 80.0f) * kPi / 180.0f;
    // in the grip's frame (the GameCube port's LocalPose): a turn of tilt - 90 degrees about X, so its up runs forward
    // along the fist, raised by the tilt, and its glass looks up out of the top of the fist toward the eyes
    const float turn = tilt - 0.5f * kPi;
    const Quat local{std::sin(turn * 0.5f), 0, 0, std::cos(turn * 0.5f)};
    const Vec3 up = quest::rotate(local, {0, 1, 0});
    const Vec3 out = quest::rotate(local, {0, 0, 1});
    const float inward = left ? 1.0f : -1.0f;  // toward the body's middle: +X for the left hand
    // its near edge on the top of the fist (the GameCube port's base: 4 cm up, 1.5 cm back), the glass's plane there; the
    // hand holds its end: the middle 30 % of its length in from the hand
    const Vec3 base{inward * s.length * 0.30f, 0.04f, 0.015f};
    const Vec3 centre = base + up * (s.height * 0.5f) - out * (s.thickness * 0.5f);
    return Pose{grip.position + quest::rotate(grip.orientation, centre), grip.orientation * local};
}

Pose phone_glass_pose(const Pose& phone, const PhoneSpec& s) {
    return Pose{phone.position + quest::rotate(phone.orientation, Vec3{0, 0, s.thickness * 0.5f + 0.00015f}),
                phone.orientation};
}

bool phone_looked_at(const Pose& phone, const Pose& head, float deg, float reach, float cone) {
    const Vec3 to_eye = head.position - phone.position;
    const float d = quest::length(to_eye);
    if (!std::isfinite(d) || d < 0.05f || d > reach) return false;
    const Vec3 dir = to_eye * (1.0f / d);
    const Vec3 n = quest::rotate(phone.orientation, {0, 0, 1});
    if (dot3(n, dir) < std::cos(deg * kPi / 180.0f)) return false;
    const Vec3 look = quest::rotate(head.orientation, {0, 0, -1});
    return dot3(look, dir * -1.0f) >= std::cos(cone * kPi / 180.0f);
}

PhoneTouch phone_touch(const Pose& glass, const PhoneSpec& s, Vec3 tip, bool was_down) {
    PhoneTouch t;
    if (!std::isfinite(tip.x) || !std::isfinite(tip.y) || !std::isfinite(tip.z) || s.screen_w <= 0 || s.screen_h <= 0) {
        return t;
    }
    const Vec3 l = quest::rotate(quest::conjugate(glass.orientation), tip - glass.position);
    if (!std::isfinite(l.x) || !std::isfinite(l.y) || !std::isfinite(l.z)) return t;
    const float u = l.x / s.screen_w + 0.5f, v = 0.5f - l.y / s.screen_h;
    t.depth = l.z;
    t.u = std::clamp(u, 0.0f, 1.0f);
    t.v = std::clamp(v, 0.0f, 1.0f);
    const bool on_picture = u > -0.05f && u < 1.05f && v > -0.05f && v < 1.05f;
    t.over = on_picture && l.z < kPhoneTouchNear && l.z > -kPhoneTouchThrough;
    t.down = t.over && l.z < (was_down ? kPhoneTouchOff : kPhoneTouchOn);
    return t;
}

int StickNav::step(float x, float y, double now) {
    if (!std::isfinite(x) || !std::isfinite(y)) x = y = 0;
    const float on = held > 0 ? 0.4f : 0.6f;
    int dir = 0;
    if (std::fabs(y) >= std::fabs(x)) {
        if (y > on) dir = kPhoneNavUp;
        else if (y < -on) dir = kPhoneNavDown;
    } else {
        if (x > on) dir = kPhoneNavRight;
        else if (x < -on) dir = kPhoneNavLeft;
    }
    if (held < 0) {
        if (std::fabs(x) < 0.3f && std::fabs(y) < 0.3f) held = 0;  // (a stick held as it began: nothing till the centre)
        return 0;
    }
    if (dir != held) {
        held = dir;
        if (dir != 0) {
            next = now + 0.45;
            return dir;
        }
        return 0;
    }
    if (dir != 0 && now >= next) {
        next = now + 0.12;
        return dir;
    }
    return 0;
}

#ifndef TVR_PHONE_NO_GL
namespace {

const char* kPhoneVs = R"(#version 300 es
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_nrm;
layout(location = 2) in vec4 a_col;
layout(location = 3) in vec2 a_uv;
layout(location = 4) in float a_kind;
uniform mat4 u_model;
uniform mat4 u_vp;
uniform vec3 u_eye;
uniform vec3 u_fwd;
out vec3 v_n;
out vec4 v_col;
out vec2 v_uv;
out float v_kind;
out vec3 v_to_eye;
out float v_ahead;
void main() {
    vec4 w = u_model * vec4(a_pos, 1.0);
    v_n = mat3(u_model) * a_nrm;
    v_col = a_col;
    v_uv = a_uv;
    v_kind = a_kind;
    v_to_eye = u_eye - w.xyz;
    v_ahead = dot(w.xyz - u_eye, u_fwd);
    gl_Position = u_vp * w;
}
)";

const char* kPhoneFs = R"(#version 300 es
precision highp float;
uniform highp sampler2D u_depth;
uniform sampler2D u_screen;  // the phone's screen (Java's picture, premultiplied, its top row first)
uniform sampler2D u_cam;     // the camera's picture (upright as GL keeps it: its first row the bottom)
uniform int u_mode;     // 0 dark (the game's picture is its own layer over it), 1 the phone's screen
uniform int u_cam_on;
uniform float u_glow;
uniform int u_hide;
uniform vec4 u_rows;    // p22, p23, p32, p33
uniform vec4 u_view;    // forward, scale, 1 / width, 1 / height
uniform vec2 u_turn;
uniform vec3 u_light;
in vec3 v_n;
in vec4 v_col;
in vec2 v_uv;
in float v_kind;
in vec3 v_to_eye;
in float v_ahead;
out vec4 o;
void main() {
    if (u_hide != 0) {  // behind what the game drew nearer (his fingers round it): as the web strands
        vec2 uv = gl_FragCoord.xy * u_view.zw;
        uv = mix(uv, 1.0 - uv, u_turn);
        float ndc = textureLod(u_depth, uv, 0.0).r * 2.0 - 1.0;
        float den = ndc * u_rows.z - u_rows.x;
        if (abs(den) > 1e-9) {
            float far = u_view.x * (u_rows.y - ndc * u_rows.w) / den / u_view.y;
            if (far > 0.0 && v_ahead > far + 0.006 + 0.004 * far) discard;
        }
    }
    vec3 v = normalize(v_to_eye);
    vec3 n = normalize(v_n);
    vec3 h = normalize(u_light + v);
    if (v_kind > 0.5 && v_kind < 1.5) {
        vec3 c = vec3(0.012, 0.012, 0.016);
        if (u_mode == 1) {
            // the phone's screen over the camera's picture (where the screen is clear), lit by itself
            vec4 ui = texture(u_screen, v_uv);
            vec3 under = u_cam_on != 0 ? texture(u_cam, vec2(v_uv.x, 1.0 - v_uv.y)).rgb : vec3(0.0);
            c = (under * (1.0 - ui.a) + ui.rgb) * u_glow;
        }
        float sheen = pow(max(dot(n, h), 0.0), 90.0) * 0.10;
        o = vec4(c + vec3(sheen), 1.0);
        return;
    }
    float diff = max(dot(n, u_light), 0.0);
    float head = max(dot(n, v), 0.0);
    float glass = step(1.5, v_kind) * step(v_kind, 2.5);
    float metal = step(2.5, v_kind);
    float spec = pow(max(dot(n, h), 0.0), glass > 0.5 ? 70.0 : 22.0) * (glass * 0.55 + metal * 0.45 + 0.05);
    vec3 c = v_col.rgb * (0.30 + 0.45 * diff + 0.35 * head) + vec3(spec);
    o = vec4(c, 1.0);
}
)";

// The world's picture turned from the view it was seen from into this eye's (the headset's own way: a turn, no parallax).
const char* kWorldVs = R"(#version 300 es
out vec2 v_uv;
void main() {
    vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
    v_uv = p * 0.5 + 0.5;
    gl_Position = vec4(p, 0.0, 1.0);
}
)";

const char* kWorldFs = R"(#version 300 es
precision highp float;
uniform sampler2D u_snap;
uniform vec4 u_fov;     // this eye's tangents: left, right, up, down
uniform vec4 u_sfov;    // the picture's
uniform mat3 u_turn;    // this eye's directions into the picture's view
in vec2 v_uv;
out vec4 o;
void main() {
    vec3 d = vec3(mix(u_fov.x, u_fov.y, v_uv.x), mix(u_fov.w, u_fov.z, v_uv.y), -1.0);
    vec3 s = u_turn * d;
    if (s.z > -1e-4) {
        o = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    vec2 t = s.xy / -s.z;
    vec2 uv = vec2((t.x - u_sfov.x) / (u_sfov.y - u_sfov.x), (t.y - u_sfov.w) / (u_sfov.z - u_sfov.w));
    vec2 edge = smoothstep(vec2(-0.02), vec2(0.0), uv) * smoothstep(vec2(1.02), vec2(1.0), uv);
    o = vec4(texture(u_snap, clamp(uv, 0.0, 1.0)).rgb * edge.x * edge.y, 1.0);
}
)";

GLuint compile_one(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = {};
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        LOGE("phone: a shader did not compile: %s", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

GLuint link_two(const char* vs_src, const char* fs_src) {
    const GLuint vs = compile_one(GL_VERTEX_SHADER, vs_src), fs = compile_one(GL_FRAGMENT_SHADER, fs_src);
    if (vs == 0 || fs == 0) {
        if (vs != 0) glDeleteShader(vs);
        if (fs != 0) glDeleteShader(fs);
        return 0;
    }
    GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glLinkProgram(p);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

GLint loc(GLuint p, const char* n) { return glGetUniformLocation(p, n); }

// The 3x3 of a turn (column-major), and the 4x4 of a pose.
void turn_matrix(const Quat& q, float m[9]) {
    const Vec3 x = quest::rotate(q, {1, 0, 0}), y = quest::rotate(q, {0, 1, 0}), z = quest::rotate(q, {0, 0, 1});
    const float c[9] = {x.x, x.y, x.z, y.x, y.y, y.z, z.x, z.y, z.z};
    std::memcpy(m, c, sizeof c);
}

Mat4 model_of(const Pose& p) {
    float r[9];
    turn_matrix(p.orientation, r);
    Mat4 m = Mat4::identity();
    for (int col = 0; col < 3; col++) {
        for (int row = 0; row < 3; row++) m.at(row, col) = r[col * 3 + row];
    }
    m.at(0, 3) = p.position.x, m.at(1, 3) = p.position.y, m.at(2, 3) = p.position.z;
    return m;
}

// The eye's view and its asymmetric frustum (OpenXR's fov angles), near 2 cm.
Mat4 view_proj(const Pose& eye, const float fov[4]) {
    const Quat inv = quest::conjugate(eye.orientation);
    float r[9];
    turn_matrix(inv, r);
    Mat4 v = Mat4::identity();
    for (int col = 0; col < 3; col++) {
        for (int row = 0; row < 3; row++) v.at(row, col) = r[col * 3 + row];
    }
    const Vec3 t = quest::rotate(inv, eye.position * -1.0f);
    v.at(0, 3) = t.x, v.at(1, 3) = t.y, v.at(2, 3) = t.z;
    const float tl = std::tan(fov[0]), tr = std::tan(fov[1]), tu = std::tan(fov[2]), td = std::tan(fov[3]);
    const float n = 0.02f, f = 50.0f;
    Mat4 p{};
    p.at(0, 0) = 2.0f / (tr - tl);
    p.at(0, 2) = (tr + tl) / (tr - tl);
    p.at(1, 1) = 2.0f / (tu - td);
    p.at(1, 2) = (tu + td) / (tu - td);
    p.at(2, 2) = -(f + n) / (f - n);
    p.at(2, 3) = -2.0f * f * n / (f - n);
    p.at(3, 2) = -1.0f;
    return p * v;
}

bool fov_ok(const float fov[4]) {
    for (int i = 0; i < 4; i++) {
        if (!std::isfinite(fov[i]) || std::fabs(fov[i]) > 1.5f) return false;
    }
    return fov[1] > fov[0] && fov[2] > fov[3];
}

}  // namespace

bool PhoneRenderer::ensure() {
    if (m_ready) return true;
    if (m_failed) return false;
    m_prog = link_two(kPhoneVs, kPhoneFs);
    m_world_prog = link_two(kWorldVs, kWorldFs);
    if (m_prog == 0 || m_world_prog == 0) {
        LOGE("phone: its shaders did not link: the phone is the old flat picture in the hand");
        if (m_prog != 0) glDeleteProgram(m_prog);
        if (m_world_prog != 0) glDeleteProgram(m_world_prog);
        m_prog = m_world_prog = 0;
        m_failed = true;
        return false;
    }
    GLuint vao = 0, vbo = 0, fbo = 0, world_vao = 0;
    glGenVertexArrays(1, &vao);
    glGenVertexArrays(1, &world_vao);
    glGenBuffers(1, &vbo);
    glGenFramebuffers(1, &fbo);
    m_vao = vao, m_vbo = vbo, m_fbo = fbo, m_world_vao = world_vao;
    glBindVertexArray(m_vao);
    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
    const GLsizei stride = sizeof(PhoneVertex);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(offsetof(PhoneVertex, pos)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(offsetof(PhoneVertex, nrm)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(offsetof(PhoneVertex, col)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(offsetof(PhoneVertex, uv)));
    glEnableVertexAttribArray(4);
    glVertexAttribPointer(4, 1, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(offsetof(PhoneVertex, kind)));
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    m_ready = true;
    LOGI("phone: ready (its own shaders: the body, and the world turned behind its menu)");
    return true;
}

bool PhoneRenderer::draw_world(unsigned snap, const Pose& snap_eye, const float snap_fov[4], unsigned texture, int w,
                               int h, const Pose& eye, const float fov[4]) {
    if (snap == 0 || texture == 0 || w <= 0 || h <= 0 || !fov_ok(fov) || !fov_ok(snap_fov) || !ensure()) return false;
    float turn[9];
    turn_matrix(quest::conjugate(snap_eye.orientation) * eye.orientation, turn);
    for (float x : turn) {
        if (!std::isfinite(x)) return false;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    glViewport(0, 0, w, h);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(m_world_prog);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, snap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glUniform1i(loc(m_world_prog, "u_snap"), 0);
    glUniform4f(loc(m_world_prog, "u_fov"), std::tan(fov[0]), std::tan(fov[1]), std::tan(fov[2]), std::tan(fov[3]));
    glUniform4f(loc(m_world_prog, "u_sfov"), std::tan(snap_fov[0]), std::tan(snap_fov[1]), std::tan(snap_fov[2]),
                std::tan(snap_fov[3]));
    glUniformMatrix3fv(loc(m_world_prog, "u_turn"), 1, GL_FALSE, turn);
    glBindVertexArray(m_world_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    m_worlds++;
    return true;
}

bool PhoneRenderer::draw_eye(const Draw& d, unsigned texture, int w, int h, const Pose& eye, const float fov[4]) {
    if (texture == 0 || w <= 0 || h <= 0 || !fov_ok(fov) || !ensure()) return false;
    if (std::fabs(m_built_length - d.spec.length) > 1e-5f || std::fabs(m_built_screen - d.spec.screen_w) > 1e-6f ||
        m_built_left != d.left) {
        std::vector<PhoneVertex> mesh;
        build_phone_mesh(d.spec, d.left, mesh);
        glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(mesh.size() * sizeof(PhoneVertex)), mesh.data(),
                     GL_STATIC_DRAW);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        m_count = static_cast<int>(mesh.size());
        m_built_length = d.spec.length;
        m_built_screen = d.spec.screen_w;
        m_built_left = d.left;
    }
    if (m_count == 0) return false;
    const Mat4 model = model_of(d.pose), vp = view_proj(eye, fov);
    for (float x : model.m) {
        if (!std::isfinite(x)) return false;
    }
    const Vec3 fwd = quest::rotate(eye.orientation, {0, 0, -1});
    glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    glViewport(0, 0, w, h);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    // a convex body: its far faces culled, the rest drawn in the mesh's order (the back's parts, the side, the glass, the
    // picture): no depth buffer of its own
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);
    glUseProgram(m_prog);
    glUniformMatrix4fv(loc(m_prog, "u_model"), 1, GL_FALSE, model.m);
    glUniformMatrix4fv(loc(m_prog, "u_vp"), 1, GL_FALSE, vp.m);
    glUniform3f(loc(m_prog, "u_eye"), eye.position.x, eye.position.y, eye.position.z);
    glUniform3f(loc(m_prog, "u_fwd"), fwd.x, fwd.y, fwd.z);
    const Vec3 light = unit({0.25f, 1.0f, 0.35f});
    glUniform3f(loc(m_prog, "u_light"), light.x, light.y, light.z);
    const bool picture = d.screen == 1 && m_screen_tex != 0;
    const bool camera = picture && d.camera && m_cam_valid && m_cam_tex != 0;
    glUniform1i(loc(m_prog, "u_mode"), picture ? 1 : 0);
    glUniform1i(loc(m_prog, "u_cam_on"), camera ? 1 : 0);
    glUniform1f(loc(m_prog, "u_glow"), std::clamp(d.glow, 0.0f, 1.5f));
    const bool hide = d.hide && d.depth != 0;
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, camera ? m_cam_tex : 0);
    glUniform1i(loc(m_prog, "u_cam"), 2);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, picture ? m_screen_tex : 0);
    glUniform1i(loc(m_prog, "u_screen"), 1);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, hide ? d.depth : 0);
    glUniform1i(loc(m_prog, "u_depth"), 0);
    glUniform1i(loc(m_prog, "u_hide"), hide ? 1 : 0);
    glUniform4f(loc(m_prog, "u_rows"), d.rows[0], d.rows[1], d.rows[2], d.rows[3]);
    glUniform4f(loc(m_prog, "u_view"), d.forward, d.scale, 1.0f / static_cast<float>(w), 1.0f / static_cast<float>(h));
    glUniform2f(loc(m_prog, "u_turn"), d.flip_x ? 1.0f : 0.0f, d.flip_y ? 1.0f : 0.0f);
    glBindVertexArray(m_vao);
    glDrawArrays(GL_TRIANGLES, 0, m_count);
    glBindVertexArray(0);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glDisable(GL_CULL_FACE);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    m_eyes++;
    return true;
}

bool PhoneRenderer::set_screen(const unsigned char* rgba, int w, int h) {
    if (rgba == nullptr || w <= 0 || h <= 0 || !ensure()) return false;
    GLint align = 4, unpack = 0;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpack);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glActiveTexture(GL_TEXTURE0);
    if (m_screen_tex == 0 || w != m_screen_w || h != m_screen_h) {
        if (m_screen_tex == 0) {
            GLuint t = 0;
            glGenTextures(1, &t);
            m_screen_tex = t;
        }
        glBindTexture(GL_TEXTURE_2D, m_screen_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        m_screen_w = w;
        m_screen_h = h;
    } else {
        glBindTexture(GL_TEXTURE_2D, m_screen_tex);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    }
    glGenerateMipmap(GL_TEXTURE_2D);  // (the glass is a few hundred of the eye's pixels across: the small levels read it)
    glBindTexture(GL_TEXTURE_2D, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, align);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, static_cast<GLuint>(unpack));
    m_screens++;
    return true;
}

bool PhoneRenderer::set_camera(unsigned fbo, int w, int h) {
    if (fbo == 0 || w <= 0 || h <= 0 || !ensure()) return false;
    constexpr int kW = 640, kH = 360;
    if (m_cam_tex == 0) {
        GLuint t = 0, f = 0;
        glGenTextures(1, &t);
        glBindTexture(GL_TEXTURE_2D, t);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kW, kH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, 0);
        glGenFramebuffers(1, &f);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, f);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
        m_cam_tex = t;
        m_cam_fbo = f;
    }
    // the middle of the game's wide picture (a phone camera's narrower view): 55 % of its width, 16:9
    const int cw = std::max(16, w * 55 / 100);
    const int ch = std::min(h, cw * 9 / 16);
    const int x0 = (w - cw) / 2, y0 = (h - ch) / 2;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_cam_fbo);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBlitFramebuffer(x0, y0, x0 + cw, y0 + ch, 0, 0, kW, kH, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    m_cam_valid = true;
    m_cameras++;
    return true;
}

void PhoneRenderer::reset() {
    // (the context that held them is gone: nothing to delete)
    m_ready = m_failed = false;
    m_prog = m_vao = m_vbo = m_fbo = 0;
    m_world_prog = m_world_vao = 0;
    m_screen_tex = m_cam_tex = m_cam_fbo = 0;
    m_screen_w = m_screen_h = 0;
    m_cam_valid = false;
    m_count = 0;
    m_built_length = m_built_screen = -1;
}
#endif

}  // namespace tvr
