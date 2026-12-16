// SPDX-License-Identifier: GPL-3.0-or-later
#include "vr/engine_camera.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/crash.h"
#include "core/log.h"
#include "vr/game_events.h"
#include "vr/player.h"

namespace tvr {
namespace {

constexpr std::uint32_t kCamSystem = 0x134f9c8;  // the camera system's singleton (the game file's address)
constexpr std::uint32_t kCamSysStack = 0x04;     // its controllers' stack (begin, end: a vector of pointers)
constexpr std::uint32_t kCamSysTop = 0x30;       // the controller that drove the camera this step
constexpr std::uint32_t kCamSysNode = 0x38;      // its engine camera node
// the node's inputs, read in one block from +0x40 (0xf0 bytes)
constexpr std::uint32_t kBlock = 0x40, kBlockSize = 0xf8;  // +0x40 .. +0x138 (the near and far planes too)
constexpr std::uint32_t kCamPos = 0x40;     // the absolute matrix's translation (getAbsolutePosition)
constexpr std::uint32_t kNodeSceneMgr = 0xe8;
constexpr std::uint32_t kCamTarget = 0x10c;
constexpr std::uint32_t kCamUp = 0x118;
constexpr std::uint32_t kCamFovy = 0x128;
constexpr std::uint32_t kCamAspect = 0x12c;
constexpr std::uint32_t kCamNear = 0x130;  // the near plane (game units; the camera system sets CameraNear, 10)
constexpr std::uint32_t kMgrActiveCam = 0x104;
constexpr std::uint32_t kCamDirty = 0x340;  // u16: bit 2, the projection to build again
// 0.6.0, the scene's culling pass from the eyes (report_cull.md, session 16)
constexpr std::uint32_t kCamBuild = 0x7b7ae8;     // the camera's matrices (r0 the node only)
constexpr std::uint32_t kSceneDraw = 0x4f7d98;    // the scene manager's draw (logged as the build's call site)
constexpr std::uint32_t kMgrOccluders = 0x9c8;    // the manager's occluders (0x163384's r0; enable byte +0x38)
// Culler_ProjThreshold, read by the plain culler 0x50e438 on every run (0x50e4a8, r3 = 0x133c430) and squared, times
// tanf(the camera's Fovy / 2) (0x50e72c); set once at start by 0x4f0918 (r0 the clip distance at 0x133c434, r1 it)
constexpr std::uint32_t kProjThreshold = 0x133c438;
// 0.6.2 (render): the camera's far plane (CCameraSceneNode: Fovy +0x128, Aspect, ZNear +0x130, ZFar +0x134), and the
// return address of the city grid culler's camera build (bl 0x7b7ae8 at 0x4ca9f0, after it set far = grid+0x64;
// report_culling 4): the far it builds with is where the city's buildings end
constexpr std::uint32_t kCamFar = 0x134;
constexpr std::uint32_t kGridBuildReturn = 0x4ca9f4;
// the scene manager's dynamic occlusion (report_culling 2): the active occluders' count and the enable byte. The
// occluder update 0x163384 returns early on the byte alone and the old count stays in use: both go to 0.
constexpr std::uint32_t kMgrOcclCount = 0x9f8, kMgrOcclEnable = 0xa00;
// the game's near plane is never pushed past this in first person (0.6.2: 12 cm in the air and in a swing, where the
// depth's precision on far fronts is worth the most and no hand comes that near the eyes)
constexpr float kNearMaxM = 0.12f;
// RedMemories' Cpu::call is static: (guest address, arguments, count) -> r0 (its on_flash_set_visible calls it from
// a hook this way: w0 0x1f82b54, x1 the arguments, w2 1). host.h's pointer type carries a Cpu* it does not take.
using CpuCallFn = std::uint32_t (*)(std::uint32_t, const std::uint32_t*, unsigned long);

// The game update's own reasons to skip gameplay this step (0x400cb4; notes/swarm/report_frameorder.md): a pause or
// loading, a scripted scene with the world frozen, a menu or overlay over the game.
struct HoldFlag {
    const char* name;
    std::uint32_t global;  // 0: the byte is at `offset` itself (a file address); else the pointer global's object
    std::uint32_t offset;
};
constexpr HoldFlag kHoldFlags[] = {
    {"the game paused or loading (0x1350cb8)", 0, 0x1350cb8},
    {"the game state's +0x30", 0x134fa70, 0x30},
    {"a scripted scene, the world frozen (game state +0x80)", 0x134fa70, 0x80},
    {"the game state's +0x83", 0x134fa70, 0x83},
    {"a menu over the game (+0x1ce)", 0x134f724, 0x1ce},
    {"a menu over the game (+0x1cf)", 0x134f724, 0x1cf},
    {"a menu over the game (+0x1d0)", 0x134f724, 0x1d0},
    {"a menu over the game (+0x1d4)", 0x134f724, 0x1d4},
    {"the level's +0x1d", 0x134f4bc, 0x1d},
};
constexpr int kHoldCount = sizeof kHoldFlags / sizeof kHoldFlags[0];
constexpr std::uint32_t kPlayerGlobal = 0x134f4b0, kPlayerPos = 0x20;

struct Inputs {
    float pos[3], target[3], up[3], fovy, aspect, near_plane;
};

CamPlan g_plan;
long g_frame = 0;
GameCam g_game;
OwnedView g_owned;
CamStats g_stats;

std::uint32_t g_node = 0;     // the node written this frame
long g_wrote_frame = -1;
// 0.6.2 a cutscene around him: the last basis the game camera gave (kept while it looks straight up or down with no up
// to tell its yaw), and the HUD panel in the world as that basis puts the room (the markers)
float g_basis[3][3] = {};
bool g_basis_valid = false;
long g_basis_frame = -1000;  // (held for half a second at most: never from an earlier cutscene)
CamPlan::Hud g_hud_mapped;
Inputs g_written{};           // what the hook wrote
Inputs g_game_in{};           // the game's own, this frame

// the head, steadied (the bone shakes with the animation) by an alpha-beta filter that steps once a frame: each call
// filters the LATEST joint read against the state the frame began with (the first camera build of a step sees the
// head one game step old, the render's sees this step's: report_frameorder.md); the frame's last sample is committed
// at the next frame's first call. It follows a steady swing, fall or run with no lag; a jump of metres is taken at once.
bool g_head_valid = false;
long g_head_frame = -1;            // the frame the state was last committed for
float g_head[3] = {}, g_head_speed[3] = {};
bool g_pending = false;            // a sample of g_pending_frame not yet committed
long g_pending_frame = -1;
float g_pending_raw[3] = {};
float g_latest[3] = {};            // the filter's output for the latest sample
long g_latest_frame = -1;

// the hold gate (once a frame, in engine_camera_plan)
long g_gate_frame = -1;
bool g_held = false;
// 0.6.1 (session 19): a hold that is no cutscene (a tutorial's pause, a prompt, the game's freeze) keeps first person:
// 0.6.0 showed the game's own chase camera around his head for it (the owner's log: 1.5 s at the start, 3.7 s in a
// fight), a lurch out of his eyes and back. Real cutscenes go to the screen (cutscene.h), far shots stay the game's.
constexpr bool kHoldKeepsFirstPerson = true;
bool held_camera() { return g_held && !kHoldKeepsFirstPerson; }
int g_held_on = 0, g_held_off = 0;
bool g_flag_bad[kHoldCount] = {};
int g_flag_last = -1;
float g_gate_player[3] = {};
bool g_gate_player_valid = false;
// what the hook hid for this step's draw, put back after the step
constexpr std::uint32_t kRenderReturn = 0x7b7da4;  // the return address of the scene draw's camera build (0x7b7d90)
// the objective arrow's camera build (bl 0x7b7ae8 at 0x333f58): after the camera system set the game's own target and
// before the actors update, which read target - position for the stick's direction and the zip target: never written
constexpr std::uint32_t kArrowCallReturn = 0x333f5c;
constexpr std::uint32_t kPlayerIcons = 0x61c;      // his four spider-sense icons (+0x61c..+0x628), 3D at his head
constexpr std::uint32_t kNodeVisible = 0x8;        // node+0xf4 bit 3: setVisible (0x745f50)
std::uint32_t g_icons_hidden[4] = {};
std::uint32_t g_arrow_hidden = 0;
// the camera system's top controller (for the log)
std::uint32_t g_ctrl_vt = 0;
int g_ctrl_depth = -1;
int g_ctrl_logs = 0;
std::uint32_t g_ctrl_seen[16] = {};

bool rd(std::uint32_t a, void* out, std::size_t n) { return guest_read(a, out, n); }

template <typename T>
T at(const std::uint8_t* block, std::uint32_t field) {
    T v;
    std::memcpy(&v, block + (field - kBlock), sizeof v);
    return v;
}

void inputs_of(const std::uint8_t* block, Inputs& in) {
    std::memcpy(in.pos, block + (kCamPos - kBlock), 12);
    std::memcpy(in.target, block + (kCamTarget - kBlock), 12);
    std::memcpy(in.up, block + (kCamUp - kBlock), 12);
    in.fovy = at<float>(block, kCamFovy);
    in.aspect = at<float>(block, kCamAspect);
    in.near_plane = at<float>(block, kCamNear);
}

void write_bytes(std::uint32_t a, const void* src, std::size_t n) {
    auto* p = guest_ptr<std::uint8_t>(a);
    if (p != nullptr) std::memcpy(p, src, n);
}

void write_inputs(std::uint32_t node, const Inputs& in) {
    write_bytes(node + kCamPos, in.pos, 12);
    write_bytes(node + kCamTarget, in.target, 12);
    write_bytes(node + kCamUp, in.up, 12);
    write_bytes(node + kCamFovy, &in.fovy, 4);
    write_bytes(node + kCamAspect, &in.aspect, 4);
    write_bytes(node + kCamNear, &in.near_plane, 4);
    std::uint16_t dirty = 0;
    if (rd(node + kCamDirty, &dirty, 2)) {
        dirty = static_cast<std::uint16_t>(dirty | 2u);
        write_bytes(node + kCamDirty, &dirty, 2);
    }
}

bool same3(const float a[3], const float b[3]) { return std::memcmp(a, b, 12) == 0; }

float dist3(const float a[3], const float b[3]) {
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return std::sqrt(x * x + y * y + z * z);
}

// One filter step from the state (g_head, g_head_speed) with `raw`, into out_pos/out_speed.
void filter_step(const float raw[3], float scale, float out_pos[3], float out_speed[3]) {
    if (!g_head_valid) {
        std::memcpy(out_pos, raw, 12);
        std::memset(out_speed, 0, 12);
        return;
    }
    float pred[3], jump = 0;
    for (int i = 0; i < 3; i++) {
        pred[i] = g_head[i] + g_head_speed[i];
        jump += (raw[i] - pred[i]) * (raw[i] - pred[i]);
    }
    if (std::sqrt(jump) > 2.0f * scale) {
        std::memcpy(out_pos, raw, 12);
        std::memset(out_speed, 0, 12);
        return;
    }
    for (int i = 0; i < 3; i++) {
        const float r = raw[i] - pred[i];
        out_pos[i] = pred[i] + 0.5f * r;
        out_speed[i] = g_head_speed[i] + 0.12f * r;
    }
}

float g_head_out[3] = {};  // the head the eyes hang from (head_filter's choice)

// The steadied head for this latest joint read (see g_head's note), then what CamPlan.head_filter takes of it: the
// filter is linear and works on each axis alone, so its vertical part is the same filter on the world's up alone.
const float* steady_head(const float raw[3], float scale);
const float* head_for_eyes(const float raw[3], float scale) {
    const float* f = steady_head(raw, scale);
    if (g_plan.head_filter == 2) {
        std::memcpy(g_head_out, f, 12);
        return g_head_out;
    }
    std::memcpy(g_head_out, raw, 12);
    if (g_plan.head_filter == 1) {
        const float* u = g_plan.world_up;
        const float ul = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
        if (ul > 0.5f && std::isfinite(ul)) {
            float k = 0;
            for (int i = 0; i < 3; i++) k += (f[i] - raw[i]) * u[i];
            k /= ul * ul;
            for (int i = 0; i < 3; i++) g_head_out[i] += k * u[i];
        }
    }
    return g_head_out;
}

const float* steady_head(const float raw[3], float scale) {
    if (g_pending && g_pending_frame != g_frame) {
        // a new frame: the last one's final sample steps the filter (several frames missed: start again)
        if (g_head_valid && g_head_frame < g_pending_frame - 3) g_head_valid = false;
        float pos[3], speed[3];
        filter_step(g_pending_raw, scale, pos, speed);
        std::memcpy(g_head, pos, 12);
        std::memcpy(g_head_speed, speed, 12);
        g_head_valid = true;
        g_head_frame = g_pending_frame;
        g_pending = false;
    }
    if (g_head_valid && g_head_frame < g_frame - 3) g_head_valid = false;
    float speed[3];
    filter_step(raw, scale, g_latest, speed);
    g_latest_frame = g_frame;
    std::memcpy(g_pending_raw, raw, 12);
    g_pending = true;
    g_pending_frame = g_frame;
    return g_latest;
}

void read_gate() {
    // the player's place: a flag set while he moves is not a hold (its meaning is inferred), so it is dropped
    std::uint32_t player = 0;
    float pos[3] = {};
    const bool have_player = rd(kPlayerGlobal + kGameLoadBias, &player, 4) && player != 0 &&
                             rd(player + kPlayerPos, pos, 12) && std::isfinite(pos[0]);
    const bool moved = have_player && g_gate_player_valid && dist3(pos, g_gate_player) > 1.0f;  // 1 cm at 100/m
    if (have_player) std::memcpy(g_gate_player, pos, 12);
    g_gate_player_valid = have_player;
    int set = -1;
    for (int i = 0; i < kHoldCount; i++) {
        if (g_flag_bad[i]) continue;
        std::uint32_t object = 0;
        std::uint32_t addr = kHoldFlags[i].offset + kGameLoadBias;
        if (kHoldFlags[i].global != 0) {
            if (!rd(kHoldFlags[i].global + kGameLoadBias, &object, 4) || object == 0) continue;
            addr = object + kHoldFlags[i].offset;
        }
        std::uint8_t b = 0;
        if (!rd(addr, &b, 1) || b == 0) continue;
        if (moved) {
            g_flag_bad[i] = true;
            LOGW("vr: %s is set while he moves: not a sign the game holds its play (left out of the hold test)",
                 kHoldFlags[i].name);
            continue;
        }
        if (set < 0) set = i;
    }
    if (set >= 0) {
        g_held_off = 0;
        if (!g_held && ++g_held_on >= 2) {
            g_held = true;
            g_flag_last = set;
            LOGI("vr: the game holds its play (%s): %s", kHoldFlags[set].name,
                 kHoldKeepsFirstPerson ? "first person goes on (a cutscene is shown its own way)"
                                       : "its own camera is shown until it plays again");
        }
    } else {
        g_held_on = 0;
        if (g_held && ++g_held_off >= 8) {
            g_held = false;
            LOGI("vr: the game plays again (it held for %s)", kHoldFlags[g_flag_last].name);
        }
    }
    // the camera system's top controller and its stack's depth, logged when they change (40 times at most)
    std::uint32_t camsys = 0, top = 0, vt = 0, stack[2] = {};
    if (rd(kCamSystem + kGameLoadBias, &camsys, 4) && camsys != 0 && rd(camsys + kCamSysTop, &top, 4) && top != 0 &&
        rd(top, &vt, 4) && rd(camsys + kCamSysStack, stack, 8)) {
        const int depth = stack[1] >= stack[0] && stack[1] - stack[0] < 0x400 ? int((stack[1] - stack[0]) / 4) : -1;
        const std::uint32_t file_vt = vt >= kGameLoadBias ? vt - kGameLoadBias : vt;
        if (file_vt != g_ctrl_vt || depth != g_ctrl_depth) {
            g_ctrl_vt = file_vt;
            g_ctrl_depth = depth;
            bool known = false;
            for (int i = 0; i < g_stats.controllers_seen && i < 16; i++) known = known || g_ctrl_seen[i] == file_vt;
            if (!known && g_stats.controllers_seen < 16) g_ctrl_seen[g_stats.controllers_seen++] = file_vt;
            if (g_ctrl_logs < 40) {
                g_ctrl_logs++;
                LOGI("vr: the game's camera is driven by controller vtable 0x%08x (%d on its stack)%s", file_vt, depth,
                     g_held ? ", the game holding its play" : "");
            }
        }
        g_stats.controller_vt = file_vt;
        g_stats.controller_depth = depth;
    }
}

}  // namespace

bool game_camera_basis(const float pos[3], const float target[3], const float up[3], const float world_up[3],
                       bool level, float mirror, float r[3], float u[3], float f[3]) {
    const auto dot = [](const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    const auto unit = [&](float* v) {
        const float l = std::sqrt(dot(v, v));
        if (!(l > 1e-6f) || !std::isfinite(l)) return false;
        for (int i = 0; i < 3; i++) v[i] /= l;
        return true;
    };
    float F[3] = {target[0] - pos[0], target[1] - pos[1], target[2] - pos[2]};
    if (!unit(F)) return false;
    // its up square to its forward: the up the engine's lookAt (0x7b7ae8) shows
    float U[3] = {up[0], up[1], up[2]};
    const float k = dot(U, F);
    for (int i = 0; i < 3; i++) U[i] -= k * F[i];
    const bool have_up = unit(U);
    if (level) {
        float W[3] = {world_up[0], world_up[1], world_up[2]};
        if (!unit(W)) return false;
        const float fw = dot(F, W);
        float flat[3];
        for (int i = 0; i < 3; i++) flat[i] = F[i] - fw * W[i];
        if (std::sqrt(dot(flat, flat)) < 0.05f) {
            // within 3 degrees of straight down (up): its picture's top (bottom) is the way it faces
            if (!have_up) return false;
            const float s = fw < 0 ? 1.0f : -1.0f, uw = dot(U, W);
            for (int i = 0; i < 3; i++) flat[i] = s * (U[i] - uw * W[i]);
        }
        if (!unit(flat)) return false;
        std::memcpy(f, flat, 12);
        std::memcpy(u, W, 12);
    } else {
        if (!have_up) return false;
        std::memcpy(f, F, 12);
        std::memcpy(u, U, 12);
    }
    r[0] = mirror * (f[1] * u[2] - f[2] * u[1]);
    r[1] = mirror * (f[2] * u[0] - f[0] * u[2]);
    r[2] = mirror * (f[0] * u[1] - f[1] * u[0]);
    return std::isfinite(r[0] + r[1] + r[2] + u[0] + u[1] + u[2] + f[0] + f[1] + f[2]);
}

void engine_camera_plan(const CamPlan& plan, long frame) {
    g_plan = plan;
    g_frame = frame;
    if (frame != g_gate_frame) {
        g_gate_frame = frame;
        read_gate();
    }
}

bool engine_camera_play_held() { return g_held; }

// The cutscene manager (0x134fa88): +4 the current cutscene, its byte +0xd 1 while it plays, its camera's controller
// in it at +0x30 and its name's characters at [+0x10]. An action shot's controller is the camera system's own, at +0x3c.
CutsceneRead engine_camera_cutscene() {
    constexpr std::uint32_t kCutsceneMgr = 0x134fa88;
    CutsceneRead out;
    std::uint32_t camsys = 0, stack[2] = {}, top = 0, action = 0;
    if (!rd(kCamSystem + kGameLoadBias, &camsys, 4) || camsys == 0 || !rd(camsys + kCamSysStack, stack, 8) ||
        stack[1] <= stack[0] || stack[1] - stack[0] > 0x400 || !rd(stack[1] - 4, &top, 4) || top == 0) {
        return out;
    }
    out.action_shot = rd(camsys + 0x3c, &action, 4) && action == top;
    std::uint32_t mgr = 0, scene = 0;
    std::uint8_t on = 0;
    if (!rd(kCutsceneMgr + kGameLoadBias, &mgr, 4) || mgr == 0 || !rd(mgr + 4, &scene, 4) || scene == 0 ||
        (scene & 3u) != 0 || !rd(scene + 0xd, &on, 1) || on != 1) {
        return out;
    }
    out.playing = top == scene + 0x30;
    static std::uint32_t s_told = 0;
    static int s_lines = 0;
    if (scene != s_told && s_lines < 60) {  // each one once as it starts
        s_told = scene;
        s_lines++;
        char name[64] = {};
        std::uint32_t chars = 0;
        if (rd(scene + 0x10, &chars, 4) && chars != 0) {
            for (int i = 0; i < 63 && rd(chars + i, name + i, 1) && name[i] >= 32 && name[i] < 127; i++) name[i + 1] = 0;
        }
        LOGI("vr: the game plays the cutscene \"%s\" (%s)", name, out.playing ? "its camera drives the picture"
             : "another camera drives the picture: not shown on the screen");
    }
    return out;
}

namespace {

// The hook's work on a build of the main camera `node` from `site` (the call's return address, a file address):
// the game's own inputs kept, and in first person the eyes' written. True when it wrote them. Run again on the same
// frame and node it writes the same (the scene hook builds before the render's build does).
bool build_inputs(std::uint32_t node, std::uint32_t site) {
    g_stats.calls++;
    std::uint32_t camsys = 0, main_node = 0, active = 0;
    if (!rd(kCamSystem + kGameLoadBias, &camsys, 4) || camsys == 0 || !rd(camsys + kCamSysNode, &main_node, 4) ||
        main_node != node) {
        g_stats.not_main++;
        return false;  // another camera (a scene's own, a cutscene's): as the game has it
    }
    std::uint8_t block[kBlockSize];
    if (!rd(node + kBlock, block, kBlockSize)) return false;
    const std::uint32_t mgr = at<std::uint32_t>(block, kNodeSceneMgr);
    if (mgr == 0 || !rd(mgr + kMgrActiveCam, &active, 4) || active != node) {
        g_stats.not_active++;
        return false;
    }
    Inputs now{};
    inputs_of(block, now);
    // 0.6.2 (render): the city grid culler's own build: its far plane is where the city's buildings end (the log)
    {
        static float s_cam_far = 0;  // the camera's own far plane (any other build)
        const float far_now = at<float>(block, kCamFar);
        if (site != kGridBuildReturn) {
            if (std::isfinite(far_now) && far_now > 0) s_cam_far = far_now;
        } else {
            g_stats.grid_builds++;
            if (std::isfinite(far_now) && far_now > 0 && far_now != g_stats.grid_far) {
                g_stats.grid_far = far_now;
                TVR_LOG_LIMITED(6, kInfo, "vr: the city's grid culler draws buildings out to %.0f m (its far plane, "
                                          "grid+0x64; the camera's own far %.0f m)", far_now / 100.0f,
                                s_cam_far / 100.0f);
            }
        }
    }
    // the game's own inputs: all of them at the frame's first call (the step before put them back), then any it
    // set again since the hook wrote
    if (g_wrote_frame != g_frame || g_node != node) {
        g_game_in = now;
    } else {
        if (!same3(now.pos, g_written.pos)) std::memcpy(g_game_in.pos, now.pos, 12);
        if (!same3(now.target, g_written.target)) std::memcpy(g_game_in.target, now.target, 12);
        if (!same3(now.up, g_written.up)) std::memcpy(g_game_in.up, now.up, 12);
        if (now.fovy != g_written.fovy) g_game_in.fovy = now.fovy;
        if (now.aspect != g_written.aspect) g_game_in.aspect = now.aspect;
        if (now.near_plane != g_written.near_plane) g_game_in.near_plane = now.near_plane;
    }
    g_game.valid = true;
    std::memcpy(g_game.pos, g_game_in.pos, 12);
    std::memcpy(g_game.target, g_game_in.target, 12);
    std::memcpy(g_game.up, g_game_in.up, 12);
    g_game.fovy = g_game_in.fovy;
    g_game.aspect = g_game_in.aspect;
    g_game.frame = g_frame;
    {
        bool known = false;
        for (int i = 0; i < g_stats.call_site_count; i++) known = known || g_stats.call_sites[i] == site;
        if (!known && g_stats.call_site_count < 16) {
            g_stats.call_sites[g_stats.call_site_count++] = site;
            LOGI("vr: the main camera is built from 0x%08x (call site %d)", site, g_stats.call_site_count);
        }
    }
    if (!g_plan.own) return false;
    if (site == kArrowCallReturn) {
        g_stats.pre_actor_skips++;
        return false;
    }
    if (g_held) g_stats.held++;
    if (held_camera()) return false;  // (kHoldKeepsFirstPerson false: the game's own camera while it holds)
    const bool cine = g_plan.at_game_camera;
    HeadFix head;
    const float* steady = nullptr;
    Inputs mine{};
    float view_f[3], view_u[3];  // the view's forward and up given the engine (unit, world)
    if (cine) {
        // 0.6.2 a cutscene around him: no head; the game camera's place and basis this step (a cut moves the view now)
        float r[3], u[3], f[3];
        if (game_camera_basis(g_game_in.pos, g_game_in.target, g_game_in.up, g_plan.world_up, g_plan.level,
                              g_plan.mirror, r, u, f)) {
            std::memcpy(g_basis[0], r, 12);
            std::memcpy(g_basis[1], u, 12);
            std::memcpy(g_basis[2], f, 12);
            g_basis_valid = true;
            g_basis_frame = g_frame;
        } else if (g_basis_valid && g_frame - g_basis_frame <= 36) {
            std::memcpy(r, g_basis[0], 12);
            std::memcpy(u, g_basis[1], 12);
            std::memcpy(f, g_basis[2], 12);
            g_stats.cine_basis_held++;
        } else {
            return false;
        }
        const auto map = [&](const float v[3], float out[3]) {
            for (int i = 0; i < 3; i++) out[i] = v[0] * r[i] + v[1] * u[i] - v[2] * f[i];
        };
        float off[3];
        map(g_plan.room_forward, view_f);
        map(g_plan.room_up, view_u);
        map(g_plan.room_offset, off);
        for (int i = 0; i < 3; i++) {
            mine.pos[i] = g_game_in.pos[i] + off[i] * g_plan.scale;
            mine.target[i] = mine.pos[i] + view_f[i] * g_plan.scale;
            mine.up[i] = view_u[i];
        }
        if (!std::isfinite(mine.pos[0] + mine.pos[1] + mine.pos[2] + mine.target[0] + mine.target[1] + mine.target[2] +
                           mine.up[0] + mine.up[1] + mine.up[2])) {
            return false;
        }
        // the HUD panel's plane for the markers, in the world as this basis puts the room
        CamPlan::Hud& h = g_hud_mapped;
        h = g_plan.hud;
        map(g_plan.hud_room_centre, h.centre);
        map(g_plan.hud_room_right, h.right);
        map(g_plan.hud_room_down, h.down);
        map(g_plan.hud_room_normal, h.normal);
        if (std::isfinite(g_game_in.fovy)) g_stats.cine_fovy_deg = g_game_in.fovy * 57.29578f;
    } else {
        head = player_head_now(g_frame);
        if (!head.valid) {
            g_stats.no_head++;
            return false;
        }
        // a shot the game's camera takes from far off (a scripted view on the main camera): as the game has it
        if (dist3(g_game_in.pos, head.pos) > 30.0f * g_plan.scale) {
            g_stats.far_shot++;
            return false;
        }
        steady = head_for_eyes(head.pos, g_plan.scale);
        for (int i = 0; i < 3; i++) {
            mine.pos[i] = steady[i] + g_plan.offset[i];
            mine.target[i] = mine.pos[i] + g_plan.forward[i] * g_plan.scale;
            mine.up[i] = g_plan.up[i];
        }
        std::memcpy(view_f, g_plan.forward, 12);
        std::memcpy(view_u, g_plan.up, 12);
    }
    mine.fovy = g_plan.fovy;
    mine.aspect = g_plan.aspect;
    // (0.6.1: 4 cm only on a wall, the plan's near_m: it costs 2.5 times the depth's precision, and far fronts whose
    // windows lie a few centimetres off them flickered through one another from 100 m on.)
    // 0.5.3: the near plane 4 cm from the eye in first person (the game's 10 units cut away a wall he crawls on, a
    // fist, a thug up close); never further than the game's own
    {
        // (0.6.2: up to 12 cm, past the game's 10 units, in the air and in a swing: the plan's near_m)
        const float want = g_plan.near_m * g_plan.scale;
        mine.near_plane = std::isfinite(g_game_in.near_plane) && g_game_in.near_plane > 0
                              ? std::min(std::max(g_game_in.near_plane, kNearMaxM * g_plan.scale), want) : want;
        static float s_logged_near = -1;
        if (mine.near_plane != s_logged_near) {
            s_logged_near = mine.near_plane;
            TVR_LOG_LIMITED(8, kInfo, "vr: the game's near plane %.2f units: first person draws from %.2f", g_game_in.near_plane,
                 mine.near_plane);
        }
    }
    write_inputs(node, mine);
    g_written = mine;
    g_node = node;
    if (g_wrote_frame != g_frame) {
        g_stats.owned_frames++;
        if (cine) g_stats.cine_frames++;
    }
    g_wrote_frame = g_frame;
    if (g_owned.frame != g_frame) g_owned.eye_count = 0;
    g_owned.valid = true;
    g_owned.frame = g_frame;
    g_owned.at_game_camera = cine;
    std::memcpy(g_owned.eye, mine.pos, 12);
    {
        bool known = false;
        for (int i = 0; i < g_owned.eye_count; i++) known = known || dist3(g_owned.eyes[i], mine.pos) < 0.01f * g_plan.scale;
        if (!known && g_owned.eye_count < 4) std::memcpy(g_owned.eyes[g_owned.eye_count++], mine.pos, 12);
    }
    std::memcpy(g_owned.forward, view_f, 12);
    std::memcpy(g_owned.up, view_u, 12);
    if (cine) {
        // (his head was not read: the eye stands for it; his position as the game has it, where it can be read)
        std::memcpy(g_owned.head, mine.pos, 12);
        std::memcpy(g_owned.raw_head, mine.pos, 12);
        std::memcpy(g_owned.root, mine.pos, 12);
        std::uint32_t player = 0;
        if (!(rd(kPlayerGlobal + kGameLoadBias, &player, 4) && player != 0 && rd(player + kPlayerPos, g_owned.player, 12))) {
            std::memcpy(g_owned.player, mine.pos, 12);
        }
        return true;  // his spider-sense icons stay: the eyes are not in his head
    }
    std::memcpy(g_owned.head, steady, 12);
    std::memcpy(g_owned.raw_head, head.pos, 12);
    std::memcpy(g_owned.player, head.player, 12);
    std::memcpy(g_owned.root, head.root, 12);
    g_stats.head_to_player = dist3(head.pos, head.player) / g_plan.scale;
    g_stats.root_to_player = dist3(head.root, head.player) / g_plan.scale;
    // the scene's draw: his spider-sense icons hang at his head node, in the eyes in first person: out of this draw
    // (the controllers buzz for the warning; the game's own state goes back after the step)
    if (site == kRenderReturn) {
        g_stats.render_calls++;
        std::uint32_t player = 0;
        if (rd(kPlayerGlobal + kGameLoadBias, &player, 4) && player != 0) {
            for (int i = 0; i < 4; i++) {
                std::uint32_t icon = 0, flags = 0;
                if (!rd(player + kPlayerIcons + 4 * i, &icon, 4) || icon == 0 || !rd(icon + 0xf4, &flags, 4)) continue;
                if ((flags & kNodeVisible) == 0) continue;
                flags &= ~kNodeVisible;
                write_bytes(icon + 0xf4, &flags, 4);
                g_icons_hidden[i] = icon;
                g_stats.icons_hidden++;
            }
        }
    }
    return true;
}

}  // namespace

bool engine_camera_hook(Cpu& cpu) {
    const std::uint32_t* r = guest_regs(cpu);
    if (r == nullptr || r[0] == 0) return false;
    build_inputs(r[0], r[14] >= kGameLoadBias ? r[14] - kGameLoadBias : r[14]);
    return false;  // the function builds the view, projection and frustum from them
}

namespace {

// Culler_ProjThreshold in first person (0x133c438): the game's own value and what the step was given
float g_thr_game = 0;
float g_thr_written = 0;
bool g_thr_wrote = false;
bool g_scene_told = false, g_scene_miss_told = false, g_no_call_told = false, g_thr_told = false;
bool g_occ_told = false, g_occ_off_told = false;

// The plain culler keeps a far node (past Culler_ClipDistance) only when (its box's half diagonal)^2 > w * thr^2 *
// tan(fovy / 2): the eyes' wide field of view would drop far things the game's own camera keeps. thr * sqrt(tan(game
// / 2) / tan(eyes / 2)) keeps what the game's camera would (never fewer than the game's own value keeps).
void scale_threshold() {
    float cur = 0;
    if (!rd(kProjThreshold + kGameLoadBias, &cur, 4)) return;
    if (!g_thr_wrote || cur != g_thr_written) g_thr_game = cur;  // the game's own (it sets it once, at start)
    const float game_fovy = g_game_in.fovy, eyes_fovy = g_plan.fovy;
    if (!std::isfinite(g_thr_game) || !(g_thr_game > 0) || g_thr_game > 100.0f) return;
    if (!(game_fovy > 0.1f && game_fovy < 3.0f) || !(eyes_fovy > 0.1f && eyes_fovy < 3.1f)) return;
    const float ratio = std::tan(0.5f * game_fovy) / std::tan(0.5f * eyes_fovy);
    if (!(ratio > 0) || !std::isfinite(ratio)) return;
    // 0.6.2 (render): PROVEN from 0x50e4ec..0x50e73c and 0x50dd30..0x50ddbc: both the clip distance and the threshold
    // are squared, and a node past the clip distance stays while half-diagonal^2 > depth * thr^2 * tan(fovy/2): a
    // SMALLER threshold keeps MORE, out to a depth 1/thr^2 as far. far_reach (Detail distance far: 2) keeps small
    // things twice as far as the game's own camera would.
    const float reach = std::isfinite(g_plan.far_reach) ? std::min(std::max(g_plan.far_reach, 1.0f), 4.0f) : 1.0f;
    const float want = g_thr_game * std::sqrt(std::min(1.0f, ratio) / reach);
    write_bytes(kProjThreshold + kGameLoadBias, &want, 4);
    g_thr_written = want;
    g_thr_wrote = true;
    g_stats.threshold_game = g_thr_game;
    g_stats.threshold_fp = want;
    if (!g_thr_told) {
        g_thr_told = true;
        LOGI("vr: first person keeps far small things %.1f times as far as the game's camera does: Culler_ProjThreshold "
             "%.2f -> %.2f (smaller keeps more; the game camera's field of view %.0f deg, the eyes' culling %.0f deg)",
             reach, g_thr_game, want, game_fovy * 57.29578f, eyes_fovy * 57.29578f);
    }
}

}  // namespace

// 0.6.0: not when the last run of this version crashed in the call (game_options then turns the occluders off in first
// person: the safe way, at some cost in draws)
bool engine_camera_scene_fix_ready() {
    static const bool s_blocked = crash::last_crash_in(crash::kPhaseSceneCall);
    if (s_blocked) {
        TVR_LOG_LIMITED(1, kWarn, "vr: culling from the eyes is off this run: the last run crashed in its camera build "
                                  "(the occluders are off in first person instead)");
    }
    return g_host.cpu_call != nullptr && !s_blocked;
}

bool engine_camera_scene_hook(Cpu& cpu) {
    const std::uint32_t* r = guest_regs(cpu);
    if (r == nullptr || r[0] == 0 || r[2] != 0) return false;  // r2 0: the pass that culls (0x4f7e24)
    const std::uint32_t mgr = r[0];
    // 0.6.2: the occlusion manager's state (report_culling 2: M+0x9f8 the active occluders, M+0xa00 the enable byte),
    // so the log proves dynamic occlusion off in first person
    {
        std::uint32_t count = 0, enable = 0;
        if (rd(mgr + kMgrOcclCount, &count, 4) && rd(mgr + kMgrOcclEnable, &enable, 1)) {
            enable &= 0xffu;
            // 0.6.2 (render): off at run time in first person as well. EnableDynamicOcclusion is read once, as the level
            // loads (log 7: 7.2 s): a game started in third person and switched to first person in the headset kept
            // it, and its list (rebuilt every 3rd draw) hides whole meshes the eyes see. Put back for third person.
            static std::uint32_t s_mgr = 0, s_enable = 0;  // the manager whose byte the port cleared, and its value
            const bool fp = true;  // 0.6.2 (the owner): every view in the headset, cutscenes and the screen too
            if (fp && (enable != 0 || count != 0)) {
                if (enable != 0) {
                    s_mgr = mgr;
                    s_enable = enable;
                }
                const std::uint8_t zero8 = 0;
                const std::uint32_t zero32 = 0;
                write_bytes(mgr + kMgrOcclEnable, &zero8, 1);
                write_bytes(mgr + kMgrOcclCount, &zero32, 4);
                g_stats.occl_turned_off++;
                TVR_LOG_LIMITED(3, kInfo, "vr: dynamic occlusion was on (enable byte %u, %u occluders): "
                                          "off at run time, every mesh in the eyes' view is drawn", enable, count);
                enable = 0;
                count = 0;
            } else if (!fp && s_mgr == mgr && s_enable != 0 && enable == 0) {
                const std::uint8_t back = static_cast<std::uint8_t>(s_enable);
                write_bytes(mgr + kMgrOcclEnable, &back, 1);
                TVR_LOG_LIMITED(3, kInfo, "vr: dynamic occlusion back on (not first person)");
                s_enable = 0;
            }
            g_stats.occl_count = count;
            g_stats.occl_enable = enable;
        }
    }
    std::uint32_t camsys = 0, node = 0, active = 0, node_mgr = 0;
    if (!rd(kCamSystem + kGameLoadBias, &camsys, 4) || camsys == 0 || !rd(camsys + kCamSysNode, &node, 4) ||
        node == 0 || !rd(mgr + kMgrActiveCam, &active, 4) || active != node || !rd(node + kNodeSceneMgr, &node_mgr, 4) ||
        node_mgr != mgr) {
        return false;  // another scene, or a cutscene's camera: as the game has it
    }
    g_stats.scene_draws++;
    if (!g_plan.own || !g_plan.cull_from_eyes || held_camera() || !engine_camera_scene_fix_ready()) return false;
    const auto call = reinterpret_cast<CpuCallFn>(g_host.cpu_call);
    if (call == nullptr) {
        if (!g_no_call_told) {
            g_no_call_told = true;
            LOGW("vr: RedMemories' Cpu::call is not reachable: the scene's culling pass stays the game camera's");
        }
        return false;
    }
    float before[3] = {};
    const bool had = rd(node + kCamPos, before, 12);
    // the eyes in the node (as the render's build will put them: his head this step), then the matrices and the
    // frustum built from them; the call goes through the runtime's hook on 0x7b7ae8, which writes the same again
    build_inputs(node, kSceneDraw);
    const std::uint32_t args[1] = {node};
    {
        crash::Phase phase(crash::kPhaseSceneCall);
        call(kCamBuild + kGameLoadBias, args, 1);
    }
    float after[3] = {};
    if (g_wrote_frame == g_frame && g_node == node && rd(node + kCamPos, after, 12) && same3(after, g_written.pos)) {
        g_stats.scene_builds++;
        if (had) {
            g_stats.cull_was_off = dist3(before, after) / g_plan.scale;
            g_stats.cull_was_off_max = std::max(g_stats.cull_was_off_max, g_stats.cull_was_off);
        }
        if (!g_scene_told) {
            g_scene_told = true;
            LOGI("vr: the scene's culling pass began with the camera %.2f m from the eyes (before 0.6.0 its occluders and "
                 "cullers ran from there): it is built from the eyes first now", g_stats.cull_was_off);
        }
        scale_threshold();
    } else {
        g_stats.scene_misses++;
        if (!g_scene_miss_told) {
            g_scene_miss_told = true;
            LOGW("vr: the scene's culling pass: the camera was not left at the eyes (%s)",
                 g_wrote_frame != g_frame ? "first person did not write this frame (no head, a far shot)"
                                          : "the build changed its place");
        }
    }
    return false;  // the draw goes on: its occluders and cullers now see the eyes' camera
}

bool engine_camera_occluder_hook(Cpu& cpu) {
    const std::uint32_t* r = guest_regs(cpu);
    if (r == nullptr || r[0] == 0 || !g_plan.own || held_camera() || g_wrote_frame != g_frame || g_node == 0) return false;
    std::uint32_t mgr = 0;
    if (!rd(g_node + kNodeSceneMgr, &mgr, 4) || mgr == 0 || r[0] != mgr + kMgrOccluders) return false;
    float at[3];
    if (!rd(g_node + kCamPos, at, 12)) return false;
    g_stats.occluder_checks++;
    const float off = dist3(at, g_written.pos) / g_plan.scale;
    if (off > 0.05f) {
        g_stats.occluder_off++;
        if (!g_occ_off_told) {
            g_occ_off_told = true;
            LOGW("vr: the occluders are updated with the camera %.2f m from the eyes", off);
        }
    } else if (!g_occ_told) {
        g_occ_told = true;
        LOGI("vr: the occluders are updated from the eyes (the camera %.3f m from them)", off);
    }
    return false;
}

namespace {
WebLine g_web_line[2];

// 0.6.3: the line as it is now: W+0x310 its state, W+0x300 its hand, W+0x308 its start (his hand joint: his own web),
// W+0x30c its end node (its place at +0x40, as the start's) or W+0x2f4 its end point
void note_web_line(std::uint32_t web) {
    std::uint32_t hand = 0, start = 0, end = 0, state = 0;
    if (!rd(web + 0x300, &hand, 4) || hand > 1 || !rd(web + 0x308, &start, 4) || start == 0 ||
        !rd(web + 0x310, &state, 4) || state == 0 || state > 3) {
        return;
    }
    const int port = hand == 0 ? 1 : 0;
    if (start != player_web_node(port)) return;
    WebLine l;
    l.state = static_cast<int>(state);
    l.frame = g_frame;
    bool ok = rd(web + 0x30c, &end, 4) && end != 0 && rd(end + kCamPos, l.end, 12);
    if (!ok) ok = rd(web + 0x2f4, l.end, 12);
    for (float v : l.end) ok = ok && std::isfinite(v) && std::fabs(v) < 1e7f;
    if (!ok || (l.end[0] == 0 && l.end[1] == 0 && l.end[2] == 0)) return;
    // two lines of one hand in a step (the last one still going as the next is shot): the one that flies or holds
    const WebLine& was = g_web_line[port];
    if (was.frame == g_frame && l.state == 3 && was.state < 3) return;
    g_web_line[port] = l;
}
}  // namespace

bool engine_camera_web_line(int hand, WebLine& out) {
    if (hand < 0 || hand > 1) return false;
    out = g_web_line[hand];
    return out.frame >= 0 && g_frame - out.frame <= 1 && out.state >= 1;
}

// 0x2c313c, the web line's update (r0 = the web line W): W+0x300 its hand (0 his right, 1 his left), W+0x308 its
// start node, which the update reads with getAbsolutePosition right after (report_webnodes.md). When the start is
// his hand joint and his arm follows that controller, the joint's world position is put at the posed palm: the web
// leaves the hand he sees. The engine's next transform pass writes the joint again from his animation.
bool engine_camera_web_hook(Cpu& cpu) {
    const std::uint32_t* r = guest_regs(cpu);
    if (r == nullptr || r[0] == 0) return false;
    g_stats.web_calls++;
    swing_anchor_line(r[0]);  // 0.6.4 Physics swinging: his swing line ends where his web holds (game_events.cpp)
    note_web_line(r[0]);
    // 0.6.2: the web lines update before the camera in the step (the 0.6.1 log: every update 'not first person'),
    // so the camera written last frame counts
    if (!g_plan.own || g_plan.at_game_camera || held_camera() || g_frame - g_wrote_frame > 1) {  // first person not on
        g_stats.web_skip[0]++;
        return false;
    }
    const std::uint32_t web = r[0];
    std::uint32_t player = 0, hand = 0, start = 0;
    if (!rd(kPlayerGlobal + kGameLoadBias, &player, 4) || player == 0 || player != player_object()) {
        g_stats.web_skip[1]++;
        return false;
    }
    if (!rd(web + 0x300, &hand, 4) || hand > 1 || !rd(web + 0x308, &start, 4) || start == 0) {
        g_stats.web_skip[2]++;
        return false;
    }
    const int port = hand == 0 ? 1 : 0;  // the port's 0 = his left
    if (!g_plan.web[port]) {
        g_stats.web_skip[3]++;
        return false;
    }
    if (start != player_web_node(port)) {
        g_stats.web_skip[4]++;
        g_stats.web_start_seen = start;
        g_stats.web_hand_node[0] = player_web_node(0);
        g_stats.web_hand_node[1] = player_web_node(1);
        return false;
    }
    std::uint32_t flags = 0;
    if (!rd(start + 0xf4, &flags, 4) || (flags & 0x800u) != 0) {
        g_stats.web_skip[5]++;
        return false;
    }
    // the eyes as the camera has them now: the latest steadied head (this step's, read again) and the plan's offset
    // the actor may update before him this step (his joint then a step old): the filter's prediction for this frame
    float pred[3];
    for (int i = 0; i < 3; i++) pred[i] = g_head[i] + g_head_speed[i];
    const float* steady = g_head_valid ? pred : g_latest;
    float palm[3];
    for (int i = 0; i < 3; i++) palm[i] = steady[i] + g_plan.offset[i] + g_plan.web_offset[port][i];
    write_bytes(start + kCamPos, palm, 12);
    g_stats.web_moves++;
    if (g_stats.web_moves == 1) LOGI("vr: his web leaves the hand you see (the web line's start moved to the palm)");
    return false;
}

namespace {

// A world point (game units) on the HUD panel by the eyes: false where it is not in front of them; x, y the panel's
// pixels (y down; may be off the panel). `dir_*` the point's direction in the panel's axes (for the edge arrows).
// (0.6.2: a cutscene around him has the panel in the room's axes: the hook mapped it with the cutscene's basis)
const CamPlan::Hud& hud_now() { return g_plan.at_game_camera ? g_hud_mapped : g_plan.hud; }

bool marker_place(const float point[3], float& x, float& y, float& dir_x, float& dir_y) {
    const CamPlan::Hud& h = hud_now();
    float d[3];
    for (int i = 0; i < 3; i++) d[i] = point[i] - g_owned.eye[i];
    const float n = d[0] * h.normal[0] + d[1] * h.normal[1] + d[2] * h.normal[2];
    dir_x = d[0] * h.right[0] + d[1] * h.right[1] + d[2] * h.right[2];
    dir_y = d[0] * h.down[0] + d[1] * h.down[1] + d[2] * h.down[2];
    const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(n > 1e-3f * len) || !(len > 0)) return false;
    const float dist = h.centre[0] * h.normal[0] + h.centre[1] * h.normal[1] + h.centre[2] * h.normal[2];
    float a = 0, b = 0;
    for (int i = 0; i < 3; i++) {
        const float hit = d[i] * (dist / n) - h.centre[i];
        a += hit * h.right[i];
        b += hit * h.down[i];
    }
    x = 0.5f * h.screen_w * (1.0f + a / h.half_w);
    y = 0.5f * h.screen_h * (1.0f + b / h.half_h);
    return std::isfinite(x) && std::isfinite(y);
}

bool markers_on() {
    const CamPlan::Hud& h = hud_now();
    return g_plan.own && !held_camera() && h.valid && g_owned.valid && g_owned.frame >= g_frame - 1 &&
           g_owned.at_game_camera == g_plan.at_game_camera && h.screen_w > 0 && h.screen_h > 0 && h.half_w > 0 &&
           h.half_h > 0;
}

void write_ints(std::uint32_t out, int x, int y) {
    const std::int32_t v[2] = {x, y};
    write_bytes(out, v, 8);
}

int clamp_int(float v) { return static_cast<int>(std::lround(std::max(-1.0e6f, std::min(1.0e6f, v)))); }

}  // namespace

// P1, 0x7b6c48: r0 the out int[2] (returned), r1 the scene's collision manager, r2 the world point, r3 a pointer to
// the camera (0: the active one). Behind the eyes: (-10000, -10000), as the game gives for behind its camera.
bool engine_camera_marker_hook(Cpu& cpu) {
    std::uint32_t* r = guest_regs(cpu);
    if (r == nullptr || r[0] == 0 || r[2] == 0) return false;
    g_stats.markers++;
    if (!markers_on()) return false;
    if (r[3] != 0) {
        std::uint32_t cam = 0, camsys = 0, main_node = 0;
        if (!rd(r[3], &cam, 4)) return false;
        if (cam != 0 && (!rd(kCamSystem + kGameLoadBias, &camsys, 4) || camsys == 0 ||
                         !rd(camsys + kCamSysNode, &main_node, 4) || cam != main_node)) {
            return false;  // another camera's: as the game has it
        }
    }
    float point[3];
    if (!rd(r[2], point, 12) || !std::isfinite(point[0]) || !std::isfinite(point[1]) || !std::isfinite(point[2])) {
        return false;
    }
    float x = 0, y = 0, dx = 0, dy = 0;
    if (marker_place(point, x, y, dx, dy)) {
        write_ints(r[0], clamp_int(x), clamp_int(y));
        g_stats.markers_placed++;
    } else {
        write_ints(r[0], -10000, -10000);
    }
    return true;  // r0 is the out pointer, as the function returns it
}

// P2, 0x18c3bc: r0 the out int[2] (returned), r1 the world point, r2 / r3 the x / y margins (float bits), [sp] the
// side's int (written only when the point is kept at an edge: 1 left, 3 right, 2 top, 0 bottom). Behind the eyes the
// point goes to the edge its direction leaves by, as the game's own.
bool engine_camera_marker_edge_hook(Cpu& cpu) {
    std::uint32_t* r = guest_regs(cpu);
    if (r == nullptr || r[0] == 0 || r[1] == 0) return false;
    g_stats.markers++;
    if (!markers_on()) return false;
    float point[3];
    if (!rd(r[1], point, 12) || !std::isfinite(point[0]) || !std::isfinite(point[1]) || !std::isfinite(point[2])) {
        return false;
    }
    float mx = 0, my = 0;
    std::memcpy(&mx, &r[2], 4);
    std::memcpy(&my, &r[3], 4);
    std::uint32_t side_ptr = 0;
    if (!rd(r[13], &side_ptr, 4)) return false;
    const float w = static_cast<float>(hud_now().screen_w), h = static_cast<float>(hud_now().screen_h);
    if (!std::isfinite(mx) || !std::isfinite(my) || mx < 0 || my < 0 || 2 * mx >= w || 2 * my >= h) return false;
    float x = 0, y = 0, dx = 0, dy = 0;
    const bool front = marker_place(point, x, y, dx, dy);
    if (front && x >= mx && x <= w - mx && y >= my && y <= h - my) {
        write_ints(r[0], clamp_int(x), clamp_int(y));
        g_stats.markers_placed++;
        return true;
    }
    // kept at the edge, on the line from the centre toward it
    float vx = front ? x - 0.5f * w : dx, vy = front ? y - 0.5f * h : dy;
    if (vx == 0 && vy == 0) vy = 1;  // straight behind: the bottom edge
    const float tx = vx != 0 ? (0.5f * w - mx) / std::fabs(vx) : 1e30f;
    const float ty = vy != 0 ? (0.5f * h - my) / std::fabs(vy) : 1e30f;
    const float t = std::min(tx, ty);
    const std::int32_t side = tx <= ty ? (vx < 0 ? 1 : 3) : (vy < 0 ? 2 : 0);
    write_ints(r[0], clamp_int(0.5f * w + vx * t), clamp_int(0.5f * h + vy * t));
    if (side_ptr != 0) write_bytes(side_ptr, &side, 4);
    g_stats.markers_placed++;
    return true;
}

bool engine_camera_arrow_hook(Cpu& cpu) {
    const std::uint32_t* r = guest_regs(cpu);
    if (r == nullptr || r[0] == 0 || !g_plan.own || held_camera() || g_wrote_frame != g_frame) return false;
    std::uint8_t hidden = 0;
    if (!rd(r[0] + 0x2f1, &hidden, 1) || hidden != 0) return false;
    hidden = 1;
    write_bytes(r[0] + 0x2f1, &hidden, 1);
    g_arrow_hidden = r[0];
    g_stats.arrows_hidden++;
    return false;
}

void engine_camera_after_step() {
    // the game's own state back: the icons it shows, the arrow it shows
    for (int i = 0; i < 4; i++) {
        const std::uint32_t icon = g_icons_hidden[i];
        g_icons_hidden[i] = 0;
        std::uint32_t flags = 0;
        if (icon == 0 || !rd(icon + 0xf4, &flags, 4)) continue;
        flags |= kNodeVisible;
        write_bytes(icon + 0xf4, &flags, 4);
    }
    if (g_arrow_hidden != 0) {
        std::uint8_t hidden = 1;
        if (rd(g_arrow_hidden + 0x2f1, &hidden, 1) && hidden == 1) {
            hidden = 0;
            write_bytes(g_arrow_hidden + 0x2f1, &hidden, 1);
        }
        g_arrow_hidden = 0;
    }
    // the culler's far-size threshold back to the game's own (unless the game set it again meanwhile)
    if (g_thr_wrote) {
        float cur = 0;
        if (rd(kProjThreshold + kGameLoadBias, &cur, 4) && cur == g_thr_written) {
            write_bytes(kProjThreshold + kGameLoadBias, &g_thr_game, 4);
        }
        g_thr_wrote = false;
    }
    if (g_wrote_frame != g_frame || g_node == 0) return;
    std::uint32_t camsys = 0, main_node = 0;
    if (!rd(kCamSystem + kGameLoadBias, &camsys, 4) || camsys == 0 || !rd(camsys + kCamSysNode, &main_node, 4) ||
        main_node != g_node) {
        return;  // that camera is gone
    }
    write_inputs(g_node, g_game_in);
}

GameCam engine_camera_game() { return g_game; }

OwnedView engine_camera_owned() { return g_owned; }

CamStats engine_camera_stats() { return g_stats; }

}  // namespace tvr
