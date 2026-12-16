// SPDX-License-Identifier: GPL-3.0-or-later
#include "vr/space_warp.h"

#include <GLES3/gl32.h>

#include <algorithm>
#include <cmath>

#include "core/log.h"

namespace tvr {
namespace {

const char* kVs = R"(#version 300 es
precision highp float;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

// u_depth: the scene's depth for this eye (0 near, 1 far), in the scene's own clip space: upside down against the eye's
// picture when u_flip is -1. The headset's depth is the other way round (1 near, 0 far: the layer's nearZ > farZ says
// so) and its z motion with it, as SH3 Quest VR gives them.
const char* kFs = R"(#version 300 es
precision highp float;
precision highp int;
uniform highp sampler2D u_depth;
uniform mat4 u_back;
uniform mat4 u_base;
uniform mat4 u_clip;
uniform vec2 u_size;
uniform float u_flip;
uniform int u_count;
uniform vec4 u_a[16];
uniform vec4 u_b[16];
uniform vec4 u_da[16];
uniform vec4 u_db[16];
layout(location = 0) out vec4 o_motion;
void main() {
    vec2 s = gl_FragCoord.xy / u_size;
    vec2 ndc = vec2(s.x * 2.0 - 1.0, (s.y * 2.0 - 1.0) * u_flip);
    float d = texture(u_depth, ndc * 0.5 + 0.5).r;
    gl_FragDepth = 1.0 - d;
    vec4 now = vec4(ndc, d * 2.0 - 1.0, 1.0);
    vec4 then = u_back * now;
    if (u_count > 0 && d < 1.0) {
        vec4 h = u_base * now;
        vec3 p = h.xyz / h.w;
        float best = 1.0;
        vec3 shift = vec3(0.0);
        for (int i = 0; i < u_count; i++) {
            vec3 ab = u_b[i].xyz - u_a[i].xyz;
            vec3 ap = p - u_a[i].xyz;
            float t = clamp(dot(ap, ab) * u_b[i].w, 0.0, 1.0);
            vec3 q = ap - ab * t;
            float k = dot(q, q) / (u_a[i].w * u_a[i].w);
            if (k < best) {
                best = k;
                shift = mix(u_da[i].xyz, u_db[i].xyz, t);
            }
        }
        if (best < 1.0) then = u_clip * vec4(p + shift, 1.0);
    }
    if (then.w <= 1e-6) {
        o_motion = vec4(0.0);
        return;
    }
    vec3 before = then.xyz / then.w;
    vec2 m = now.xy - before.xy;
    o_motion = vec4(m.x, m.y * u_flip, before.z - now.z, 0.0);
}
)";

GLuint compile(GLenum type, const char* src) {
    const GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[600] = {};
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        LOGE("smoother motion: a shader did not compile: %s", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

}  // namespace

bool SpaceWarp::wanted(int mode, bool play, double now, double work_seconds, double period_seconds) {
    if (mode == 0 || !play) {
        m_auto_on = false;
        m_auto_since = -1;
        return false;
    }
    if (mode == 1) return true;
    // by itself: the frames' mean work over about a second against one display's time. On above 92% of it, for at least
    // five seconds; off again when they take under 70% (a full-rate picture is better where it can be had)
    if (m_auto_since < 0) {
        m_auto_since = now;
        m_auto_mean = work_seconds;
        m_auto_on = false;
        return false;
    }
    m_auto_mean += (std::min(work_seconds, 0.05) - m_auto_mean) * 0.04;
    if (!m_auto_on && now - m_auto_since > 1.0 && m_auto_mean > period_seconds * 0.92) {
        m_auto_on = true;
        m_auto_since = now;
        TVR_LOG_LIMITED(20, kInfo, "smoother motion: on (the game's frames take %.1f ms, a display's time is %.1f)",
                        m_auto_mean * 1000.0, period_seconds * 1000.0);
    } else if (m_auto_on && now - m_auto_since > 5.0 && m_auto_mean < period_seconds * 0.70) {
        m_auto_on = false;
        m_auto_since = now + 4.0;  // (and not on again for five seconds)
        TVR_LOG_LIMITED(20, kInfo, "smoother motion: off (the game's frames take %.1f ms: every picture can be its own)",
                        m_auto_mean * 1000.0);
    }
    return m_auto_on;
}

void SpaceWarp::reset() {
    m_prog = m_vao = m_fbo = m_sampler = 0;
    m_failed = false;
    m_then = WarpView{};
    m_body_then = WarpBody{};
}

void SpaceWarp::none() {
    m_then = WarpView{};
    m_body_then = WarpBody{};
    m_given = false;
}

bool SpaceWarp::ensure() {
    if (m_prog != 0) return true;
    if (m_failed) return false;
    const GLuint v = compile(GL_VERTEX_SHADER, kVs), f = compile(GL_FRAGMENT_SHADER, kFs);
    if (v != 0 && f != 0) {
        m_prog = glCreateProgram();
        glAttachShader(m_prog, v);
        glAttachShader(m_prog, f);
        glLinkProgram(m_prog);
        GLint ok = 0;
        glGetProgramiv(m_prog, GL_LINK_STATUS, &ok);
        if (!ok) {
            glDeleteProgram(m_prog);
            m_prog = 0;
        }
    }
    if (v != 0) glDeleteShader(v);
    if (f != 0) glDeleteShader(f);
    if (m_prog == 0) {
        m_failed = true;
        LOGE("smoother motion: off (its shader)");
        return false;
    }
    const auto u = [&](const char* n) { return glGetUniformLocation(m_prog, n); };
    m_u_back = u("u_back");
    m_u_base = u("u_base");
    m_u_clip = u("u_clip");
    m_u_size = u("u_size");
    m_u_flip = u("u_flip");
    m_u_count = u("u_count");
    m_u_a = u("u_a[0]");
    m_u_b = u("u_b[0]");
    m_u_da = u("u_da[0]");
    m_u_db = u("u_db[0]");
    glUseProgram(m_prog);
    glUniform1i(u("u_depth"), 0);
    glGenVertexArrays(1, &m_vao);
    glGenFramebuffers(1, &m_fbo);
    glGenSamplers(1, &m_sampler);
    glSamplerParameteri(m_sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glSamplerParameteri(m_sampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glSamplerParameteri(m_sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glSamplerParameteri(m_sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glSamplerParameteri(m_sampler, GL_TEXTURE_COMPARE_MODE, GL_NONE);
    return true;
}

bool SpaceWarp::draw(const quest::MotionTarget& t, unsigned depth, const WarpMotion& m, int eye, bool flipped) {
    glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.motion, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, t.depth, 0);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    const bool ok = status == GL_FRAMEBUFFER_COMPLETE;
    if (ok) {
        glViewport(0, 0, t.width, t.height);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_POLYGON_OFFSET_FILL);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_ALWAYS);
        glDepthMask(GL_TRUE);
        glDepthRangef(0.0f, 1.0f);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glUseProgram(m_prog);
        glBindVertexArray(m_vao);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, depth);
        glBindSampler(0, m_sampler);
        glUniformMatrix4fv(m_u_back, 1, GL_FALSE, m.back[eye].m);
        glUniformMatrix4fv(m_u_base, 1, GL_FALSE, m.to_then[eye].m);    // (the limbs are in last frame's base space)
        glUniformMatrix4fv(m_u_clip, 1, GL_FALSE, m.clip_then[eye].m);
        glUniform2f(m_u_size, static_cast<float>(t.width), static_cast<float>(t.height));
        glUniform1f(m_u_flip, flipped ? -1.0f : 1.0f);
        glUniform1i(m_u_count, m.limbs);
        if (m.limbs > 0) {
            glUniform4fv(m_u_a, m.limbs, &m.limb_a[0][0]);
            glUniform4fv(m_u_b, m.limbs, &m.limb_b[0][0]);
            glUniform4fv(m_u_da, m.limbs, &m.limb_da[0][0]);
            glUniform4fv(m_u_db, m.limbs, &m.limb_db[0][0]);
        }
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindSampler(0, 0);
        glBindVertexArray(0);
        glDisable(GL_DEPTH_TEST);
    } else {
        TVR_LOG_LIMITED(1, kWarn, "smoother motion: the headset's motion images cannot be drawn into (0x%x)", status);
    }
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return ok;
}

void SpaceWarp::frame(quest::Headset& headset, const WarpView& now, const WarpBody& body, const unsigned depth[2],
                      bool fresh) {
    if (!headset.makes_frames()) return;
    quest::SpaceWarpFrame out;
    const auto again = [&](const char* why) {
        TVR_LOG_LIMITED(6, kInfo, "smoother motion: none this frame (%s)%s", why,
                        m_given ? ": the last again, marked to skip" : "");
        if (m_given) {
            out.kept = true;  // the headset stays at its half rate (falling out and back in flickers)
            headset.space_warp(out);
        }
    };
    if (!fresh) return again("the game drew nothing");
    if (!now.valid || depth[0] == 0 || depth[1] == 0 || !(now.far_m > now.near_m) || !(now.near_m > 0)) {
        m_then = WarpView{};
        return again(!now.valid ? "the frame's camera was not seen" : depth[0] == 0 || depth[1] == 0
                         ? "no depth of the scene" : "the camera's depth range");
    }
    if (!ensure()) return again("its shader failed");
    const WarpMotion m = warp_motion(m_then, now, m_body_then, body);
    m_then = now;
    m_body_then = body;
    for (int e = 0; e < 2; e++) {
        m_clip[e] = now.base_to_clip[e];
        quest::MotionTarget t;
        if (!headset.motion_target(e, t) || t.width < 1 || t.height < 1) return again("the headset gave no image");
        if (!draw(t, depth[e], m, e, now.flipped)) return again("the images could not be drawn into");
    }
    out.drawn[0] = out.drawn[1] = true;
    out.depth_zero = now.far_m;
    out.depth_one = now.near_m;
    out.skip = m.cut;
    out.delta_valid = m.delta_valid && !m.cut;
    if (out.delta_valid) {
        out.delta = m.delta;
        const float dm = quest::length(m.delta.position);
        const float dw = std::fabs(m.delta.orientation.w);
        const float deg = 2.0f * std::acos(dw < 1.0f ? dw : 1.0f) * 57.29578f;
        m_moved++;
        m_moved_most_m = std::max(m_moved_most_m, dm);
        m_moved_most_deg = std::max(m_moved_most_deg, deg);
    }
    headset.space_warp(out);
    if (!m_given) {
        TVR_LOG_LIMITED(10, kInfo, "smoother motion: given to the headset (depth %.2f to %.0f m, %d parts of his body): it "
                        "makes every other picture", now.near_m, now.far_m, m.limbs);
    }
    m_given = true;
    m_frames++;
    m_cuts += m.cut ? 1 : 0;
}

}  // namespace tvr
