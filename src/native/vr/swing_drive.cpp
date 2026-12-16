// SPDX-License-Identifier: GPL-3.0-or-later
#include "vr/swing_drive.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>

#include "core/crash.h"
#include "core/log.h"
#include "game/guest.h"
#include "vr/player.h"
#include "vr/swing_physics.h"

namespace tvr {
namespace {

using quest::Vec3;
constexpr std::uint32_t kBias = kGameLoadBias;
constexpr std::uint32_t kPlayer = 0x134f4b0;        // -> the player
constexpr std::uint32_t kWorldHolder = 0x134f4bc;   // -> +0x48: the collision world
constexpr std::uint32_t kSwingUpdate = 0x2dae3c, kReadyUpdate = 0x2cb8a4;
constexpr std::uint32_t kGlobalNew = 0x1a63ac;      // (bytes)
// the state types (body_state.h): 17 ReadySwing, 19 Swing, 20 SwingOut, 21 StraightUp, 32 every jump and fall
constexpr int kReady = 17, kSwing = 19, kOut = 20, kAir = 32;
constexpr float kRiseAfter = 15.0f, kFallAfter = 22.0f;  // m/s2 once the web is let go

std::mutex g_lock;
DriveAsk g_ask;
DriveState g_state;
DriveStats g_stats;
Vec3 g_zip;
double g_zip_until = -1;

// the game's thread only
bool g_inside = false;
bool g_riding = false;
SwingState g_s;
SwingBlock g_block;
Vec3 g_last_at, g_last_move;
float g_last_dt = 0;
double g_stood_since = -1;
float g_lowest = 0;
Vec3 g_air_v;                 // his speed in the air as of the last step
double g_air_at = -10;
bool g_leaving = false;       // let go: the speed to go on with, until the game has him in the air
Vec3 g_leave_v;
double g_leave_until = -1;
bool g_flying = false;        // ... and it goes on
float g_fly_level = 0;
double g_step_at = -10;
std::uint32_t g_buffer = 0;   // guest memory for a ray

using CallFn = std::uint32_t (*)(std::uint32_t, const std::uint32_t*, unsigned long);

std::uint32_t rd(std::uint32_t a) { return guest::read_u32(a); }
double clock_now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool calls_allowed() {
    static const bool s_blocked = crash::last_crash_in(crash::kPhaseSwingCall);
    if (s_blocked) {
        TVR_LOG_LIMITED(1, kWarn, "vr: Physics swinging is the game's own pendulum this run: the last run crashed in its step");
    }
    return g_host.cpu_call != nullptr && !s_blocked;
}
std::uint32_t game_call(std::uint32_t target, const std::uint32_t* args, unsigned long n) {
    crash::Phase phase(crash::kPhaseSwingCall);
    return reinterpret_cast<CallFn>(g_host.cpu_call)(target, args, n);
}

// The movement component (player+0x16c): his own way (+0xa0, unit) and speed (+0xac, at most +0xb0), and a fall along the
// gravity's way (+0xb4, unit): its speed +0xc4 (under 0 he rises), growing by +0xc8 a second.
struct Mover {
    float* way = nullptr;       // +0xa0..+0xb0
    float* down = nullptr;      // +0xb4..+0xc8
    std::uint32_t at = 0;
    bool find(std::uint32_t player) {
        at = player != 0 ? rd(player + 0x16c) : 0;
        if (at == 0 || (at & 3u) != 0) return false;
        way = guest_ptr<float>(at + 0xa0);
        down = guest_ptr<float>(at + 0xb4);
        return way != nullptr && down != nullptr;
    }
    float& speed() const { return way[3]; }
    float& top() const { return way[4]; }
    float& falling() const { return down[4]; }
    float& weight() const { return down[5]; }
    Vec3 total(float sc) const {
        const Vec3 v = (Vec3{way[0], way[1], way[2]} * way[3] + Vec3{down[0], down[1], down[2]} * down[4]) * (1.0f / sc);
        return swing_detail::finite(v) ? v : Vec3{0, 0, 0};
    }
    void set_way(const Vec3& v, float sc) const {  // (m/s) all of it his own
        const float l = quest::length(v);
        if (l > 0.02f) way[0] = v.x / l, way[1] = v.y / l, way[2] = v.z / l;
        speed() = l * sc;
        if (!(top() >= speed())) top() = speed();
    }
    // a throw: the level part his own, the rest the fall's, as the game's jumps have it
    void set_throw(const Vec3& v, const Vec3& up, float sc) const {
        const Vec3 g{down[0], down[1], down[2]};
        const float rise = swing_detail::dot(v, up);
        if (!(swing_detail::dot(g, up) < -0.9f)) return set_way(v, sc);
        set_way(v - up * rise, sc);
        falling() = -rise * sc;
        weight() = (rise > 0 ? kRiseAfter : kFallAfter) * sc;
    }
    bool wall(Vec3& out) const {
        const auto* touch = guest_ptr<const std::uint8_t>(at + 0x5d);
        const float* n = guest_ptr<const float>(at + 0x80);
        if (touch == nullptr || n == nullptr || *touch == 0) return false;
        out = Vec3{n[0], n[1], n[2]};
        const float l = quest::length(out);
        if (!(l > 0.5f && l < 2.0f)) return false;
        out = out * (1.0f / l);
        return true;
    }
};

Vec3 up_of(const DriveAsk& a) {
    Vec3 u{0, 0, 0};
    (a.up_axis == 0 ? u.x : a.up_axis == 1 ? u.y : u.z) = a.up_sign;
    return u;
}

// How far his feet are over what is under him: the ray the game's own swing casts (d3.txt: the world's slot +0x3c, the
// nearest hit with its point), from his hips down. NAN: nothing within 16 m.
float height_under(std::uint32_t player, const Mover& m, const Vec3& at, const Vec3& up, float sc) {
    if (!calls_allowed()) return NAN;
    const std::uint32_t holder = rd(kWorldHolder + kBias);
    const std::uint32_t world = holder != 0 ? rd(holder + 0x48) : 0;
    const std::uint32_t table = world != 0 ? rd(world) : 0;
    const std::uint32_t fn = table >= kBias ? rd(table + 0x3c) : 0;
    if (fn < kBias || player == 0) return NAN;
    if (g_buffer == 0) {
        const std::uint32_t bytes = 0x90;
        g_buffer = game_call(kGlobalNew + kBias, &bytes, 1);
    }
    auto* mem = g_buffer != 0 ? guest_ptr<unsigned char>(g_buffer) : nullptr;
    if (mem == nullptr) return NAN;
    std::memset(mem, 0, 0x90);
    const Vec3 a = (at + up * 0.9f) * sc, b = (at - up * 16.0f) * sc;
    const float ends[6] = {a.x, a.y, a.z, b.x, b.y, b.z};
    std::memcpy(mem, ends, sizeof ends);
    const std::uint32_t far = 0x7f7fffffu;
    std::memcpy(mem + 0x20 + 0x24, &far, 4);
    const std::uint32_t args[7] = {world, g_buffer, g_buffer + 12, 1, 0x77, g_buffer + 0x20, rd(m.at + 0x4c)};
    const std::uint32_t hit = game_call(fn, args, 7);
    std::lock_guard<std::mutex> hold(g_lock);
    g_stats.rays++;
    if ((hit & 0xff) == 0) return NAN;
    float p[3];
    std::memcpy(p, mem + 0x20 + 8, sizeof p);
    const float h = swing_detail::dot(at - Vec3{p[0], p[1], p[2]} * (1.0f / sc), up);
    if (!std::isfinite(h) || h < -1.0f || h > 16.5f) return NAN;
    g_stats.ray_hits++;
    return std::max(h, 0.0f);
}

bool take_zip(Vec3& v, double now) {
    std::lock_guard<std::mutex> hold(g_lock);
    if (now > g_zip_until) return false;
    v = v + g_zip;
    g_zip_until = -1;
    g_stats.zips++;
    return true;
}

// A step on the web, after the game's own state has had its say (`state`: the Swing state; 0: ReadySwing, or with `air`
// a jump or a fall the game has not made a swing of yet: the web bears him from the moment it holds).
void ride(const DriveAsk& ask, std::uint32_t player, std::uint32_t state, float dt, bool air = false) {
    Mover m;
    const float* pos = guest_ptr<const float>(player + 0x20);
    const float sc = ask.per_metre;
    if (pos == nullptr || !m.find(player) || !(sc > 1)) return;
    const Vec3 up = up_of(ask);
    const Vec3 at = Vec3{pos[0], pos[1], pos[2]} * (1.0f / sc);
    dt = std::clamp(dt, 0.001f, 0.05f);
    const double now = clock_now();
    bool began = false;
    if (!g_riding) {
        g_riding = began = true;
        g_s = SwingState{};
        g_s.v = now - g_air_at < 0.15 ? g_air_v : g_leaving && now < g_leave_until ? g_leave_v : m.total(sc);
        g_block = SwingBlock{};
        g_stood_since = -1;
        g_lowest = swing_detail::dot(at, up);
    } else if (g_last_dt > 0 && state != 0) {  // (only where his speed alone moves him: the Swing state)
        const bool b = g_block.step(g_s.v, g_last_move, (at - g_last_at) * (1.0f / g_last_dt));
        if (b) {
            std::lock_guard<std::mutex> hold(g_lock);
            g_stats.blocked++;
        }
    }
    g_leaving = g_flying = false;
    SwingIn in;
    in.up = up;
    in.steer = Vec3{ask.steer[0], ask.steer[1], ask.steer[2]};
    for (int h = 0; h < 2; h++) {
        const DriveHold& a = ask.hold[h];
        in.hold[h].on = a.on;
        in.hold[h].id = a.id;
        in.hold[h].anchor = Vec3{a.anchor[0], a.anchor[1], a.anchor[2]} * (1.0f / sc);
        in.hold[h].hand = Vec3{a.hand[0], a.hand[1], a.hand[2]} * (1.0f / sc);
    }
    in.height = height_under(player, m, at, up, sc);
    in.wall = m.wall(in.wall_out);
    take_zip(g_s.v, now);
    swing_step(g_s, at, in, swing_tuning(ask.boosted), dt);
    if (air) m.set_throw(g_s.move, up, sc);  // (as the game's jumps have it: a fall of none would be a landing)
    else m.set_way(g_s.move, sc), m.falling() = 0;
    m.weight() = 0;
    const int bears = g_s.pull[1] > g_s.pull[0] ? 1 : g_s.pull[0] > 0 ? 0 : in.hold[0].on ? 0 : 1;
    if (state != 0) {
        if (float* f = guest_ptr<float>(state + 0x88)) *f = quest::length(g_s.move) * sc;
        // (its own pull toward the pivot never needed: the rope as long as he is from it, and a little)
        float* pivot = guest_ptr<float>(state + 0x64);
        float* rope = guest_ptr<float>(state + 0x2c);
        const DriveHold& a = ask.hold[bears];
        const Vec3 d = in.hold[bears].anchor - at;
        if (pivot != nullptr && rope != nullptr && swing_detail::dot(d, up) > 2.0f) {
            std::copy(a.anchor, a.anchor + 3, pivot);
            *rope = (quest::length(d) + 1.0f) * sc;
        }
        // the swing goes on for as long as a web is held: its "over" (the end of its canned arc), its "stuck" (he hangs
        // still) and its "hit a wall" are the player's to say now
        if (auto* over = guest_ptr<std::uint8_t>(state + 0x18)) *over = 0;
        if (auto* stuck = guest_ptr<std::uint8_t>(player + 0x360)) *stuck = 0;
        if (auto* out = guest_ptr<std::uint32_t>(player + 0x34c)) {
            if (*out == 2) *out = 0;
        }
    }
    g_last_at = at;
    g_last_move = g_s.move;
    g_last_dt = dt;
    const bool low = std::isfinite(in.height) && in.height < 0.25f && quest::length(g_last_move) < 3.0f &&
                     swing_detail::dot(g_s.v, up) < 0.5f;
    if (!low) g_stood_since = -1;
    else if (g_stood_since < 0) g_stood_since = now;
    const float high = swing_detail::dot(at, up);
    g_lowest = std::min(g_lowest, high);
    std::lock_guard<std::mutex> hold(g_lock);
    g_state.riding = true;
    g_state.stood = low && now - g_stood_since > 0.2;
    g_state.speed = quest::length(g_s.v);
    g_state.height = in.height;
    g_state.skimming = g_s.skimming;
    for (int h = 0; h < 2; h++) g_state.pull[h] = g_s.pull[h], g_state.loose[h] = in.hold[h].on ? g_s.loose[h] : 0;
    g_stats.steps++;
    g_stats.rides += began ? 1 : 0;
    g_stats.kept += state != 0 ? 1 : 0;
    g_stats.skims += g_s.skimming ? 1 : 0;
    g_stats.fastest = std::max(g_stats.fastest, g_state.speed);
    g_stats.highest = std::max(g_stats.highest, high - g_lowest);
}

// Off the web: the speed he had is his.
void leave(double now) {
    if (!g_riding) return;
    g_riding = false;
    g_leaving = true;
    g_leave_v = g_s.v;
    g_leave_until = now + 0.5;
    std::lock_guard<std::mutex> hold(g_lock);
    g_state = DriveState{};
    g_stats.releases++;
    g_stats.let_go_at = quest::length(g_leave_v);
}

bool wrapped(Cpu& cpu, std::uint32_t self, bool swing) {
    if (g_inside) return false;  // our own call: the game's code
    const std::uint32_t* r = guest_regs(cpu);
    if (r == nullptr) return false;
    const std::uint32_t state = r[0], ms = r[1], player = r[2];
    if (state == 0 || player == 0 || player != rd(kPlayer + kBias) || ms == 0 || ms > 250) return false;
    DriveAsk ask;
    {
        std::lock_guard<std::mutex> hold(g_lock);
        ask = g_ask;
    }
    const bool held = ask.physics && (ask.hold[0].on || ask.hold[1].on);
    if (!held || !calls_allowed()) {
        leave(clock_now());
        return false;
    }
    const std::uint32_t args[3] = {state, ms, player};
    g_inside = true;
    game_call(self + kBias, args, 3);
    g_inside = false;
    ride(ask, player, swing ? state : 0, static_cast<float>(ms) * 0.001f);
    return true;
}

}  // namespace

void swing_drive_set(const DriveAsk& ask) {
    DriveAsk a = ask;
    for (DriveHold& h : a.hold) {
        for (int i = 0; i < 3; i++) {
            if (!std::isfinite(h.anchor[i]) || std::fabs(h.anchor[i]) > 1e7f || !std::isfinite(h.hand[i])) h.on = false;
        }
    }
    float l = 0;
    for (float s : a.steer) l += s * s;
    if (!std::isfinite(l)) a.steer[0] = a.steer[1] = a.steer[2] = 0;
    else if (l > 1) for (float& s : a.steer) s /= std::sqrt(l);
    std::lock_guard<std::mutex> hold(g_lock);
    g_ask = a;
}

void swing_drive_zip(const float mps[3]) {
    const Vec3 z{mps[0], mps[1], mps[2]};
    if (!swing_detail::finite(z) || quest::length(z) > 40) return;
    const double now = clock_now();
    std::lock_guard<std::mutex> hold(g_lock);
    g_zip = now < g_zip_until ? g_zip + z : z;  // (both hands at once: both)
    g_zip_until = now + 0.8;
}

DriveState swing_drive_state() {
    std::lock_guard<std::mutex> hold(g_lock);
    return g_state;
}
DriveStats swing_drive_stats() {
    std::lock_guard<std::mutex> hold(g_lock);
    const DriveStats s = g_stats;
    g_stats = DriveStats{};
    return s;
}

bool swing_update_hook(Cpu& cpu) { return wrapped(cpu, kSwingUpdate, true); }
bool ready_swing_update_hook(Cpu& cpu) { return wrapped(cpu, kReadyUpdate, false); }

// Once a game step, whatever he does: his speed in the air noted for the next web, a zip from the ground given as he
// leaves it, and the speed he let go with kept up while he flies on.
void swing_drive_step() {
    const double now = clock_now();
    const float dt = static_cast<float>(std::clamp(now - g_step_at, 0.0, 0.05));
    g_step_at = now;
    DriveAsk ask;
    {
        std::lock_guard<std::mutex> hold(g_lock);
        ask = g_ask;
    }
    const std::uint32_t player = rd(kPlayer + kBias);
    Mover m;
    if (!ask.physics || player == 0 || !m.find(player)) {
        leave(now);
        g_leaving = g_flying = false;
        return;
    }
    const int type = player_move_type();
    const bool air = type == kOut || type == kAir;
    if (air && (ask.hold[0].on || ask.hold[1].on) && calls_allowed()) {
        ride(ask, player, 0, dt, true);
        return;
    }
    if (g_riding && type != kReady && type != kSwing) leave(now);  // (let go, or the game took him elsewhere)
    if (g_riding) return;
    const Vec3 up = up_of(ask);
    const float sc = ask.per_metre;
    if (!air) {
        g_flying = false;
        if (g_leaving && now > g_leave_until) g_leaving = false;
        return;
    }
    Vec3 v = m.total(sc);
    const bool go_on = g_leaving && now < g_leave_until;
    g_leaving = false;
    if (go_on) v = g_leave_v;
    const bool zip = take_zip(v, now);
    if (go_on || zip) {
        m.set_throw(v, up, sc);
        g_flying = true;
        g_fly_level = quest::length(v - up * swing_detail::dot(v, up));
        std::lock_guard<std::mutex> hold(g_lock);
        g_stats.flights++;
    } else if (g_flying) {
        Vec3 out;
        const bool wall = m.wall(out);
        const Vec3 way{m.way[0], m.way[1], m.way[2]};
        const Vec3 steer{ask.steer[0], ask.steer[1], ask.steer[2]};
        // the stick against his way slows him, the air hardly
        g_fly_level -= g_fly_level * 0.05f * dt + (swing_detail::dot(way, steer) < -0.3f ? 14.0f * dt : 0.0f);
        if (wall) g_fly_level = 0;
        if (g_fly_level > 4.0f && std::fabs(swing_detail::dot(way, up)) < 0.3f && m.speed() < g_fly_level * sc) {
            m.speed() = g_fly_level * sc;
            if (!(m.top() >= m.speed())) m.top() = m.speed();
        }
        const Vec3 g{m.down[0], m.down[1], m.down[2]};
        if (swing_detail::dot(g, up) < -0.9f) m.weight() = (m.falling() < 0 ? kRiseAfter : kFallAfter) * sc;
        v = m.total(sc);
    }
    g_air_v = v;
    g_air_at = now;
}

}  // namespace tvr
