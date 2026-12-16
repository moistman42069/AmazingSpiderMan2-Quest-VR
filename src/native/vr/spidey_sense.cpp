// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR (0.6.4): the optional Spider-Sense's game side and the port's use of the game's own sounds
// (spidey_sense.h). Everything here calls the game from one place: a hook at the entry of its slow-motion update
// 0x331168, which its main loop runs once a step on its own thread. Addresses as the ELF has them (guest = + the load
// bias); what each function does and takes: notes session 23, read in the disassembly.
#include "vr/spidey_sense.h"

#include <atomic>
#include <cmath>
#include <cstring>

#include "core/crash.h"
#include "core/log.h"
#include "game/guest.h"

namespace tvr {
namespace {

constexpr std::uint32_t kBias = kGameLoadBias;
constexpr std::uint32_t kSetSlowMotion = 0x330f70;  // (factor %, real ms, flag): returns at once over a frame-counted one
constexpr std::uint32_t kSlowState = 0x134fedc;     // +0xc frames left, +0x10 ms left
constexpr std::uint32_t kSlowFactor = 0x133c294;    // percent
constexpr std::uint32_t kTimeScale = 0x1340d78;     // the game clock's scale (float)
constexpr std::uint32_t kSoundManager = 0x13530fc;  // (a pointer; 0 until the game made it)
constexpr std::uint32_t kPlayEvent = 0x4ddf00;      // (out handle, manager, name, vec3 (zeros: not placed), 0, 1, 1)
constexpr std::uint32_t kReleaseHandle = 0xb84214;  // (the handle): the sound plays on
constexpr std::uint32_t kGlobalNew = 0x1a63ac;      // (bytes)
constexpr const char* kSenseEvent = "ev_sfx_mc_spider_sense";

using CallFn = std::uint32_t (*)(std::uint32_t, const std::uint32_t*, unsigned long);

// The frame asks (before the step), the hook answers (in it): the same thread, atomics for safety.
std::atomic<bool> g_ask{false};
std::atomic<int> g_answer{0};          // 1 the slow motion began, -1 refused
std::atomic<bool> g_sense_silent{false};  // ... and the game's sound did not play
constexpr int kSoundMost = 4;
std::atomic<const char*> g_sounds[kSoundMost];
std::atomic<long> g_played{0}, g_hook_runs{0};
bool g_ours = false;                   // the slow motion running is the port's (the hook's)
std::uint32_t g_buffer = 0;            // guest memory for a sound's handle, place and name

std::uint32_t rd(std::uint32_t a) { return guest::read_u32(a); }
int rd_int(std::uint32_t file_address) { return static_cast<int>(rd(file_address + kBias)); }

std::uint32_t game_call(std::uint32_t file_address, const std::uint32_t* args, unsigned long n) {
    const auto call = reinterpret_cast<CallFn>(g_host.cpu_call);
    crash::Phase phase(crash::kPhaseSenseCall);
    return call(file_address + kBias, args, n);
}

bool calls_allowed() {
    static const bool s_blocked = crash::last_crash_in(crash::kPhaseSenseCall);
    if (s_blocked) {
        TVR_LOG_LIMITED(1, kWarn, "vr: the Spider-Sense and the webs' own sounds are off this run: the last run crashed in one "
                                  "of their calls");
    }
    return g_host.cpu_call != nullptr && !s_blocked;
}

bool play_event(const char* name) {
    const std::uint32_t manager = rd(kSoundManager + kBias);
    const std::size_t len = std::strlen(name);
    if (manager == 0 || len == 0 || len > 60) return false;
    if (g_buffer == 0) {
        const std::uint32_t bytes = 0xC0;
        g_buffer = game_call(kGlobalNew, &bytes, 1);
        if (g_buffer == 0) return false;
    }
    auto* p = guest_ptr<unsigned char>(g_buffer);
    if (p == nullptr) return false;
    std::memset(p, 0, 0xC0);
    std::memcpy(p + 0x60, name, len + 1);
    const std::uint32_t args[7] = {g_buffer, manager, g_buffer + 0x60, g_buffer + 0x40, 0, 1, 1};
    game_call(kPlayEvent, args, 7);
    game_call(kReleaseHandle, &g_buffer, 1);
    g_played.fetch_add(1, std::memory_order_relaxed);
    return true;
}

SpideyGesture g_gesture;
double g_event_at[4] = {-100, -100, -100, -100};  // the start, not ready, a touch, the cooldown over
int g_event_hand[4] = {-1, -1, -1, -1};
double g_play_for = 0, g_last = -1;
SpideyStats g_stats;

}  // namespace

bool spidey_slowmo_hook(Cpu& cpu) {
    (void)cpu;
    g_hook_runs.fetch_add(1, std::memory_order_relaxed);
    const bool ask = g_ask.exchange(false, std::memory_order_relaxed);
    const int left = rd_int(kSlowState + 0x10), frames = rd_int(kSlowState + 0xc);
    if (g_ours && (left <= 0 || rd_int(kSlowFactor) != kSenseFactor)) g_ours = false;  // over, or the game's own now
    if (ask) {
        if (left > 0 || frames > 0 || !calls_allowed()) {
            g_answer.store(-1, std::memory_order_relaxed);
        } else {
            const std::uint32_t args[3] = {static_cast<std::uint32_t>(kSenseFactor), static_cast<std::uint32_t>(kSenseMs), 0};
            game_call(kSetSlowMotion, args, 3);
            g_ours = rd_int(kSlowState + 0x10) > 0 && rd_int(kSlowFactor) == kSenseFactor;
            g_answer.store(g_ours ? 1 : -1, std::memory_order_relaxed);
            if (g_ours) g_sense_silent.store(!play_event(kSenseEvent), std::memory_order_relaxed);
        }
    } else if (g_ours && left <= kSenseRampMs) {
        // the last part eases back toward full speed (then the game's own timer ends it)
        const std::uint32_t args[3] = {static_cast<std::uint32_t>(kSenseRampFactor), static_cast<std::uint32_t>(left), 0};
        if (calls_allowed()) game_call(kSetSlowMotion, args, 3);
        g_ours = false;
    }
    for (auto& s : g_sounds) {
        const char* name = s.exchange(nullptr, std::memory_order_relaxed);
        if (name != nullptr && calls_allowed()) play_event(name);
    }
    return false;
}

void game_sound(const char* event) {
    for (auto& s : g_sounds) {
        const char* none = nullptr;
        if (s.compare_exchange_strong(none, event, std::memory_order_relaxed)) return;
    }
}

float spidey_game_time_scale() {
    const float* f = guest_ptr<const float>(kTimeScale + kBias);
    return f != nullptr && std::isfinite(*f) && *f > 0.001f && *f < 10.0f ? *f : 1.0f;
}

SpideyFrame spidey_sense_frame(const quest::FrameInfo& fi, bool enabled, float cooldown, bool play, double now) {
    SpideyFrame out;
    const double dt = g_last >= 0 ? std::clamp(now - g_last, 0.0, 0.25) : 0.0;
    g_last = now;
    // what the hook did in the last step
    const int answer = g_answer.exchange(0, std::memory_order_relaxed);
    const auto feel = [&](int which, int hand) { g_event_at[which] = now, g_event_hand[which] = hand; };
    if (answer > 0) {
        g_gesture.started(now, cooldown);
        feel(0, -1);
        g_stats.started++;
        out.started = true;
        out.silent = g_sense_silent.load(std::memory_order_relaxed);
        LOGI("vr: Spider-Sense: the game slowed to %d%% for %.1f s (its own slow motion and sound%s); ready again in %.0f s",
             kSenseFactor, kSenseMs / 1000.0, out.silent ? ", the port's: the game's did not play" : "", cooldown);
    } else if (answer < 0) {
        g_gesture.refused();
        feel(1, g_event_hand[2]);
        g_stats.refused++;
    }
    static double s_asked_at = -1;
    if (g_gesture.busy() && s_asked_at >= 0 && now - s_asked_at > 1.0) {  // the game ran no step to answer in
        g_ask.store(false, std::memory_order_relaxed);
        g_gesture.refused();
    }
    SenseInput in;
    in.now = now;
    in.enabled = enabled;
    in.cooldown = cooldown;
    in.play = play;
    in.head = fi.head;
    in.head_valid = true;
    const quest::Controls& c = fi.controls;
    for (int h = 0; h < 2; h++) {
        in.hand[h].valid = fi.hand_valid[h];
        in.hand[h].grip_pos = fi.hand_grip[h].position;
        in.hand[h].aim_rot = fi.hand_aim[h].orientation;
        in.hand[h].grip = h == 0 ? c.left_grip : c.right_grip;
        in.hand[h].trigger = h == 0 ? c.left_trigger : c.right_trigger;
    }
    const SenseAsk ask = g_gesture.update(in);
    if (ask.fire) {
        g_ask.store(true, std::memory_order_relaxed);
        s_asked_at = now;
        g_event_hand[2] = ask.hand;
        g_stats.asked++;
    }
    if (ask.not_ready) feel(1, ask.hand), g_stats.not_ready++;
    if (ask.touched) feel(2, ask.hand);
    if (ask.back) feel(3, -1);
    for (int h = 0; h < 2; h++) {
        const auto t = [&](int which) {
            const bool mine = g_event_hand[which] < 0 || g_event_hand[which] == h;
            return mine ? static_cast<float>(now - g_event_at[which]) : -1.0f;
        };
        out.amp[h] = std::max({sense_tingle(t(0), h), sense_not_ready(t(1)), sense_touch(t(2)), sense_back(t(3))});
    }
    if (enabled && play) g_play_for += dt;
    out.hint = enabled && play && g_play_for > 20.0;
    return out;
}

SpideyStats spidey_stats() {
    SpideyStats s = g_stats;
    s.sounds = g_played.exchange(0, std::memory_order_relaxed);
    s.hook_runs = g_hook_runs.exchange(0, std::memory_order_relaxed);
    g_stats = SpideyStats{};
    return s;
}

}  // namespace tvr
