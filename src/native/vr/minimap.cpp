// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR 0.6.1: the game's minimap (minimap.h): the objective read out of the game's memory, and the GL passes
// that fade the disc on the HUD's picture and draw it on the wrist.
#include "vr/minimap.h"

#include <GLES3/gl32.h>

#include <cmath>
#include <cstdio>

#include "core/host.h"
#include "core/log.h"
#include "vr/player.h"

namespace tvr::minimap {
namespace {

// ---- the guest (process_vm_readv through guest_read: a wrong pointer is a failed read)
bool rd(std::uint32_t address, std::uint32_t& v) {
    v = 0;
    return address >= 0x10000 && guest_read(address, &v, 4);
}

bool rd_vec3(std::uint32_t address, float out[3]) {
    if (address < 0x10000 || !guest_read(address, out, 12)) return false;
    for (int i = 0; i < 3; i++) {
        if (!std::isfinite(out[i]) || std::fabs(out[i]) > 1e8f) return false;
    }
    return true;
}

// ---- GL
GLuint g_fade_prog = 0, g_wrist_prog = 0, g_vao = 0, g_fbo = 0;
GLint g_fade_alpha = -1, g_fade_size = -1, g_fade_hud = -1, g_wrist_alpha = -1, g_wrist_hud = -1;
bool g_failed = false;

const char* kVs = R"(#version 300 es
out vec2 v_uv;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    v_uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

// The disc's pixels of the HUD's copy times u_alpha (blended GL_ZERO, GL_SRC_ALPHA: the picture's colour and coverage
// both scaled, as its alpha is premultiplied), unless the line right of the corner is drawn on in the HUD's own picture.
// %s (on the #version line: a template, port_shader_check.py leaves it): the shared numbers (minimap.h).
const char* kFadeFs = R"(#version 300 es%s
precision highp float;
uniform sampler2D u_hud;
uniform vec2 u_size;
uniform float u_alpha;
out vec4 o_color;
void main() {
    vec2 st = vec2(gl_FragCoord.x / u_size.x, 1.0 - gl_FragCoord.y / u_size.y) * kStage;
    float inside = 1.0 - smoothstep(kInner, kOuter, distance(st, kCentre));
    int drawn = 0;
    for (int i = 0; i < kSamples; i++) {
        float y = mix(kCornerY0, kCornerY1, float(i) / float(kSamples - 1));
        if (texture(u_hud, vec2(kCornerX / kStage.x, 1.0 - y / kStage.y)).a > 0.25) drawn++;
    }
    float keep = drawn >= kCovered ? 1.0 : 0.0;
    o_color = vec4(0.0, 0.0, 0.0, mix(1.0, u_alpha, inside * (1.0 - keep)));
}
)";

// The wrist's picture: the disc out of the HUD's picture, round, times u_alpha (premultiplied); its top the map's.
const char* kWristFs = R"(#version 300 es%s
precision highp float;
uniform sampler2D u_hud;
uniform float u_alpha;
in vec2 v_uv;
out vec4 o_color;
void main() {
    vec2 st = kCentre + vec2(v_uv.x * 2.0 - 1.0, 1.0 - v_uv.y * 2.0) * kOuter;
    float inside = 1.0 - smoothstep(kInner, kOuter, distance(st, kCentre));
    vec4 c = texture(u_hud, vec2(st.x / kStage.x, 1.0 - st.y / kStage.y));
    o_color = c * (inside * u_alpha);
}
)";

GLuint compile(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = {};
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        LOGE("minimap: a shader did not compile: %s", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

GLuint link(const char* fs_body) {
    char consts[512];
    std::snprintf(consts, sizeof consts,
                  "\nprecision highp float;\nconst vec2 kStage = vec2(%.1f, %.1f);\nconst vec2 kCentre = vec2(%.1f, %.1f);\n"
                  "const float kInner = %.1f;\nconst float kOuter = %.1f;\nconst float kCornerX = %.1f;\n"
                  "const float kCornerY0 = %.1f;\nconst float kCornerY1 = %.1f;\nconst int kSamples = %d;\n"
                  "const int kCovered = %d;\n",
                  kStageW, kStageH, kDiscX, kDiscY, kDiscInner, kDiscOuter, kCornerX, kCornerY0, kCornerY1,
                  kCornerSamples, kCornerCovered);
    char fs[2048];
    std::snprintf(fs, sizeof fs, fs_body, consts);
    GLuint v = compile(GL_VERTEX_SHADER, kVs), f = compile(GL_FRAGMENT_SHADER, fs);
    if (v == 0 || f == 0) {
        if (v != 0) glDeleteShader(v);
        if (f != 0) glDeleteShader(f);
        return 0;
    }
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        LOGE("minimap: a program did not link");
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

bool ensure() {
    if (g_failed) return false;
    if (g_fade_prog != 0) return true;
    g_fade_prog = link(kFadeFs);
    g_wrist_prog = link(kWristFs);
    if (g_fade_prog == 0 || g_wrist_prog == 0) {
        g_failed = true;  // the disc stays as the game draws it (shown), the wrist's picture none
        LOGE("minimap: its GL programs could not be made: the HUD's map stays shown and the wrist shows none");
        return false;
    }
    g_fade_alpha = glGetUniformLocation(g_fade_prog, "u_alpha");
    g_fade_size = glGetUniformLocation(g_fade_prog, "u_size");
    g_fade_hud = glGetUniformLocation(g_fade_prog, "u_hud");
    g_wrist_alpha = glGetUniformLocation(g_wrist_prog, "u_alpha");
    g_wrist_hud = glGetUniformLocation(g_wrist_prog, "u_hud");
    glGenVertexArrays(1, &g_vao);
    glGenFramebuffers(1, &g_fbo);
    LOGI("minimap: the disc's GL passes made (the HUD's fade, the wrist's picture)");
    return true;
}

void begin_pass(unsigned dst_tex, int w, int h, unsigned hud_tex) {
    glBindFramebuffer(GL_FRAMEBUFFER, g_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst_tex, 0);
    glViewport(0, 0, w, h);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, hud_tex);
    glBindSampler(0, 0);
    glBindVertexArray(g_vao);
}

void end_pass() {
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glBindVertexArray(0);
    glBindTexture(GL_TEXTURE_2D, 0);
}

}  // namespace

Objective read_objective() {
    Objective o;
    std::uint32_t arrow = 0;
    if (!rd(kArrowGlobal + kGameLoadBias, arrow)) {
        o.why = "the arrow's global unread";
        return o;
    }
    if (arrow == 0) {
        o.why = "no arrow object";
        return o;
    }
    std::uint8_t set = 0;
    if (!guest_read(arrow + kArrowSet, &set, 1)) {
        o.why = "the arrow unread";
        return o;
    }
    std::uint32_t v = 0;
    if (set != 0) {
        if (!rd(arrow + kArrowId, v)) {
            o.why = "the arrow's id unread";
            return o;
        }
        o.source = 1;
    } else {
        // the game's own fallback (0x334244..0x334254): the minimap widget's tracked circle
        std::uint32_t state = 0, hud = 0, map = 0;
        if (!rd(kGameStateGlobal + kGameLoadBias, state) || state == 0 || !rd(state + kStateHud, hud) || hud == 0 ||
            !rd(hud + kHudMinimap, map) || map == 0 || !rd(map + kMinimapId, v)) {
            o.why = "the map widget unread";
            return o;
        }
        o.source = 2;
    }
    o.id = static_cast<std::int32_t>(v);
    if (o.id == kNoId) {
        o.seen = Seen::kNone;
        o.why = "no target";
        return o;
    }
    std::uint32_t header = 0, root = 0;
    if (o.id >= kSplitId) {
        std::uint32_t world = 0, m = 0;
        if (!rd(kEntitiesGlobal + kGameLoadBias, world) || world == 0 || !rd(world + kEntitiesMap, m) || m == 0 ||
            !rd(m + kMapRoot, root)) {
            o.why = "the entities' map unread";
            return o;
        }
        header = m + kMapHeader;
    } else {
        std::uint32_t others = 0;
        if (!rd(kOthersGlobal + kGameLoadBias, others) || others == 0 || !rd(others + kOthersRoot, root)) {
            o.why = "the other map unread";
            return o;
        }
        header = others + kOthersHeader;
    }
    const int found = map_find(rd, header, root, o.id, o.entity);
    if (found < 0) {
        o.why = "the map's tree unread";
        return o;
    }
    if (found == 0) {
        o.seen = Seen::kNone;  // the game hides its arrow then (0x333f1c) and forgets the target
        o.why = "the target is not in the map";
        return o;
    }
    std::uint32_t player = 0;
    if (!rd(kPlayerGlobal + kGameLoadBias, player) || player == 0 || !rd_vec3(player + kPosition, o.player)) {
        o.why = "the player unread";
        return o;
    }
    if (!rd_vec3(o.entity + kPosition, o.pos)) {
        o.why = "the target's place unread";
        return o;
    }
    const float dx = o.pos[0] - o.player[0], dy = o.pos[1] - o.player[1], dz = o.pos[2] - o.player[2];
    o.metres = std::sqrt(dx * dx + dy * dy + dz * dz) * kUnitsToMetres;
    o.seen = Seen::kKnown;
    o.why = "";
    return o;
}

bool read_map_frame(float out[9]) {
    std::uint32_t state = 0, hud = 0, map = 0;
    if (!rd(kGameStateGlobal + kGameLoadBias, state) || state == 0 || !rd(state + kStateHud, hud) || hud == 0 ||
        !rd(hud + kHudMinimap, map) || map == 0) {
        return false;
    }
    return guest_read(map + kMinimapFrame, out, 9 * sizeof(float));
}

void fade_panel_disc(unsigned panel_tex, int pw, int ph, unsigned hud_tex, float alpha) {
    if (panel_tex == 0 || hud_tex == 0 || pw <= 0 || ph <= 0 || !(alpha < 0.999f)) return;
    if (!ensure()) return;
    alpha = std::clamp(std::isfinite(alpha) ? alpha : 1.0f, 0.0f, 1.0f);
    begin_pass(panel_tex, pw, ph, hud_tex);
    // only the corner the disc is in (y up in GL)
    const int x1 = std::min(pw, static_cast<int>(std::ceil((kDiscX + kDiscOuter) / kStageW * pw)) + 2);
    const int y0 = std::max(0, static_cast<int>(std::floor((1.0f - (kDiscY + kDiscOuter) / kStageH) * ph)) - 2);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, y0, x1, ph - y0);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_ZERO, GL_SRC_ALPHA, GL_ZERO, GL_SRC_ALPHA);
    glUseProgram(g_fade_prog);
    glUniform1i(g_fade_hud, 0);
    glUniform2f(g_fade_size, static_cast<float>(pw), static_cast<float>(ph));
    glUniform1f(g_fade_alpha, alpha);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    end_pass();
}

void draw_wrist_disc(unsigned dst_tex, int w, int h, unsigned hud_tex, float alpha) {
    if (dst_tex == 0 || hud_tex == 0 || w <= 0 || h <= 0) return;
    if (!ensure()) return;
    alpha = std::clamp(std::isfinite(alpha) ? alpha : 0.0f, 0.0f, 1.0f);
    begin_pass(dst_tex, w, h, hud_tex);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glUseProgram(g_wrist_prog);
    glUniform1i(g_wrist_hud, 0);
    glUniform1f(g_wrist_alpha, alpha);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    end_pass();
}

void gl_reset() {
    g_fade_prog = g_wrist_prog = g_vao = g_fbo = 0;
    g_failed = false;
}

}  // namespace tvr::minimap
