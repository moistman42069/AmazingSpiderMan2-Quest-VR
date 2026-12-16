// SPDX-License-Identifier: GPL-3.0-or-later
#include "vr/game_events.h"

#include <atomic>
#include <cmath>
#include <cstring>

#include "core/crash.h"
#include "core/log.h"
#include "vr/engine_camera.h"
#include "vr/game_options.h"
#include "vr/motion.h"
#include "vr/spidey_sense.h"

namespace tvr {
namespace {

// Counted by the hooks (the game's thread), taken by the VR frame.
std::atomic<int> g_hits_given{0};
std::atomic<int> g_hits_taken{0};
std::atomic<int> g_spider_sense{0};
std::atomic<int> g_landings{0};
std::atomic<int> g_swing_webs{0};
std::atomic<int> g_shots[2];
std::atomic<int> g_heavy{0};
std::atomic<int> g_steps{0};
std::atomic<int> g_counters{0};
std::atomic<int> g_aimed_id{-1};
std::atomic<int> g_aimed_kind{0};
std::atomic<int> g_aimed_hand{-1};

// The hands' lines (combat_aim) and the log's numbers: set and read on the game's thread (combat_aim is called by the
// frame before it runs the step, on the thread that runs the step).
CombatAim g_aim[2];
long g_aim_frame = -1;
CombatStats g_stats;

constexpr std::uint32_t kBias = kGameLoadBias;

std::uint32_t rd(std::uint32_t a) { return guest::read_u32(a); }
std::uint8_t rd8(std::uint32_t a) {
    const auto* p = guest_ptr<const std::uint8_t>(a);
    return p != nullptr ? *p : 0;
}

// Whether `obj` is the player: its vtable's slot holds this function (each of the hooked ones is the player class's
// own: report_combat.md, session 13; the vtable word at 0x12fa50c holds 0x2d7934, at 0x12fa534 0x2f1f38, so his
// vtable pointer is 0x12fa490, as civ found by slot +0x50 = 0x12fa4e0). The words in guest memory carry the load bias
// (elf::load relocates them); the file's value is accepted too.
bool is_player(std::uint32_t obj, std::uint32_t slot, std::uint32_t fn) {
    if (obj == 0) return false;
    const std::uint32_t vt = rd(obj);
    if (vt < kBias) return false;  // not a pointer into the game's loaded image
    const std::uint32_t w = rd(vt + slot);
    return w == fn + kBias || w == fn;
}

// The player's character class (the one vtable, around 0x12fa4c0, whose slots hold these two; about 60 game-object classes
// share that layout and none of them has either function, so both run for Spider-Man only):
//  - 0x2be7fc: one of his attacks landed on a target (reached through vtable slot 0x12fa4c8, 0x2bf6ec, only when he
//    is the hit's attacker and there is a target): it looks the attack up in his attack table, gives its points
//    (the HUD's "showCombo", 0x56c664) and its hit effects. Entry: push {r4-r11, lr}.
//  - 0x2e2fd4: he was hurt (vtable slot 0x12fa4c0; the enemies' classes have their own there): his knock-back, the
//    hurt sound, "EV_VO_SPIDERMAN_HURT", the electric sparks on his hands. Entry: push {r4-r11, lr}.
bool hit_given_hook(Cpu&) {
    g_hits_given.fetch_add(1, std::memory_order_relaxed);
    return false;
}

bool hit_taken_hook(Cpu&) {
    g_hits_taken.fetch_add(1, std::memory_order_relaxed);
    return false;
}

// 0x27eaac: the player's spider-sense shown (r0 the player, r1 which of its four icons 0..3 at +0x61c..+0x628 to show,
// r2 how long, at +0x630). Called where a blow is coming at him (0x32ce34, right before the "ev_sfx_mc_spider_sense"
// sound at 0x32ce3c; 0x31b4d0; 0x3eeaf8). 0x27eb98 hides them all.
bool spider_sense_hook(Cpu&) {
    g_spider_sense.fetch_add(1, std::memory_order_relaxed);
    return false;
}

// 0x27eb98: all four spider-sense icons hidden (r0 the player; push {r4, lr}; mov r4, r0). Enemy message 0xd8's
// handler (inside 0x326aec) calls it at 0x326ca0 and then SHOWS icon 0 itself for 3000 ms (0x326ca4..0x326cbc: [r4 +
// 0x61c]'s vtable +0x4c with r1 = 1, +0x630 = 0xbb8), without 0x27eaac. Only that call (the return address 0x326ca4)
// is the warning; the 11 other callers just hide them. (0.5.2/0.5.3 hooked 0x326ca4 itself, inside the function, which
// turned the AOT engine off: game_events.h.)
bool icons_reset_hook(Cpu& cpu) {
    const std::uint32_t lr = guest_regs(cpu)[14] & ~1u;
    if (lr == 0x326ca4 + kBias) g_spider_sense.fetch_add(1, std::memory_order_relaxed);
    return false;
}

std::atomic<int> g_swing_hand_want{-1};
std::atomic<bool> g_web_pull{false};
std::atomic<bool> g_web_pull_used{false};
std::atomic<long> g_web_pulls{0};

// 0x2da5a0 CanMCDoStraightUpJump (r0 the player; entry push {r4-r8, lr}; mov r5, r0). While the port's web pull is
// pending: yes (r0 = 1), once, then the game's own answer again.
bool straight_up_hook(Cpu& cpu) {
    if (!g_web_pull.load(std::memory_order_relaxed)) return false;
    std::uint32_t* r = guest_regs(cpu);
    if (r == nullptr || r[0] == 0 || r[0] != rd(0x134f4b0 + kBias)) return false;
    g_web_pull.store(false, std::memory_order_relaxed);
    g_web_pull_used.store(true, std::memory_order_relaxed);
    g_web_pulls.fetch_add(1, std::memory_order_relaxed);
    r[0] = 1;
    return true;
}
std::atomic<long> g_swing_hands_set{0};

// 0.6.4 Physics swinging: the web's end the game's next swing hangs from (set_swing_anchor; world, game units)
std::atomic<bool> g_anchor_on{false};
std::atomic<float> g_anchor[3];
std::atomic<long> g_anchor_pivots{0}, g_anchor_lines{0}, g_anchor_refused{0}, g_swing_enters{0};
std::atomic<float> g_anchor_rope{0};  // the game's rope length at the last swing given our pivot (units)
// ... and its rope taken in (set_swing_reel): the Swing state (a guest address) that hangs from our pivot
std::atomic<std::uint32_t> g_reel_state{0};
std::atomic<float> g_reel_rate{0}, g_reel_least{0}, g_reeled{0}, g_reel_shortest{0};

bool anchor_now(float out[3]) {
    if (!g_anchor_on.load(std::memory_order_relaxed)) return false;
    for (int i = 0; i < 3; i++) {
        out[i] = g_anchor[i].load(std::memory_order_relaxed);
        if (!std::isfinite(out[i]) || std::fabs(out[i]) > 1e7f) return false;
    }
    return true;
}

// 0.6.4 the Swing state's enter 0x2ef280 (r0 the state, r2 the player; push {r4-r11, lr}; mov r1, #0): it takes the
// hold point player+0x354/+0x358/+0x35c as the swing's PIVOT (state+0x64..+0x6c) and the rope's length from it
// (state+0x2c = |pivot - player+0x20|), pushing a pivot that lies behind him ahead first (notes/swarm/session18/
// controls/d3.txt lines 2030-2071); the swing's update 0x2dae3c swings him about that pivot at that length (d3.txt).
// The game's own pick (0x2d8048, as CanSwing passes) and its web shot (0x2ef080) write the same three floats, so a
// write here only changes which point this swing hangs from: the web's end (Physics swinging), checked by the lead
// (web_swing.h anchor_for_game: above him, 3..45 m away). Plain floats in the player's own swing fields; no pointer.
bool swing_enter_hook(Cpu& cpu) {
    std::uint32_t* r = guest_regs(cpu);
    if (r == nullptr) return false;
    g_swing_enters.fetch_add(1, std::memory_order_relaxed);
    g_reel_state.store(0, std::memory_order_relaxed);
    float a[3];
    if (!anchor_now(a)) return false;
    const std::uint32_t player = rd(0x134f4b0 + kBias);
    float* hold = player != 0 && r[2] == player ? guest_ptr<float>(player + 0x354) : nullptr;
    const float* at = player != 0 ? guest_ptr<const float>(player + 0x20) : nullptr;
    if (hold == nullptr || at == nullptr) {
        g_anchor_refused.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    for (int i = 0; i < 3; i++) hold[i] = a[i];
    const float dx = a[0] - at[0], dy = a[1] - at[1], dz = a[2] - at[2];
    g_anchor_rope.store(std::sqrt(dx * dx + dy * dy + dz * dz), std::memory_order_relaxed);
    g_anchor_pivots.fetch_add(1, std::memory_order_relaxed);
    g_reel_state.store(r[0], std::memory_order_relaxed);
    return false;
}

// 0.6.4 the Swing state's update 0x2dae3c (r0 the state, r1 the ms, r2 the player; push {r4-r11, lr}; mov r7, r0): when
// he is farther from the pivot than the rope state+0x2c is long, it moves him toward it, the step capped by the time and
// cast for walls first (d3.txt lines 460-520). So the rope made shorter here, a little each update, reels him in the
// game's own way. Only the swing the port gave its pivot (the state its enter hook saw), only ever shorter.
bool swing_update_hook(Cpu& cpu) {
    const float rate = g_reel_rate.load(std::memory_order_relaxed);
    if (!(rate > 0)) return false;
    const std::uint32_t* r = guest_regs(cpu);
    if (r == nullptr || r[0] == 0 || r[0] != g_reel_state.load(std::memory_order_relaxed)) return false;
    const std::uint32_t player = rd(0x134f4b0 + kBias);
    if (player == 0 || r[2] != player) return false;
    const int ms = static_cast<int>(r[1]);
    if (ms <= 0 || ms > 200) return false;
    float* rope = guest_ptr<float>(r[0] + 0x2c);
    const float least = g_reel_least.load(std::memory_order_relaxed);
    if (rope == nullptr || !std::isfinite(*rope) || *rope < 1.0f || *rope > 1e5f || !(least > 0) || *rope <= least) {
        return false;
    }
    const float to = std::max(least, *rope - rate * static_cast<float>(ms) * 0.001f);
    g_reeled.store(g_reeled.load(std::memory_order_relaxed) + (*rope - to), std::memory_order_relaxed);
    const float was = g_reel_shortest.load(std::memory_order_relaxed);
    if (was <= 0 || to < was) g_reel_shortest.store(to, std::memory_order_relaxed);
    *rope = to;
    return false;
}

// ---- his animation events: 0x2f1f38 (player vtable slot +0xa4, word at 0x12fa534), r0 the player, r1 the event's name
// (a C string), once per event as the animation reaches it (report_combat.md session 13, part 5; the names are the
// handler's own strcmp literals, tools: s15 evcmp.py). Entry: push {r4-r11, lr}; mov r4, r0.
bool anim_event_hook(Cpu& cpu) {
    const std::uint32_t* r = guest_regs(cpu);
    if (!is_player(r[0], 0xa4, 0x2f1f38)) return false;
    const char* p = guest_ptr<const char>(r[1]);
    if (p == nullptr) return false;
    char n[32];
    size_t len = 0;
    while (len < sizeof(n) - 1 && p[len] != 0) {
        n[len] = p[len];
        len++;
    }
    if (len == sizeof(n) - 1) return false;  // longer than any it handles
    n[len] = 0;
    g_stats.events++;
    if (std::strcmp(n, "landing_sound") == 0) g_landings.fetch_add(1, std::memory_order_relaxed);
    else if (std::strcmp(n, "swing_web_shoot") == 0) {
        g_swing_webs.fetch_add(1, std::memory_order_relaxed);
        const int want = g_swing_hand_want.load(std::memory_order_relaxed);
        std::uint8_t* hand = want >= 0 ? guest_ptr<std::uint8_t>(r[0] + 0x361) : nullptr;
        if (hand != nullptr) {
            *hand = want == 0 ? 1 : 0;  // the game's 1 = his left
            g_swing_hands_set.fetch_add(1, std::memory_order_relaxed);
        }
    }
    else if (std::strcmp(n, "combatshootl") == 0 || std::strcmp(n, "combatsealballshootl") == 0)
        g_shots[0].fetch_add(1, std::memory_order_relaxed);
    else if (std::strcmp(n, "combatshootr") == 0 || std::strcmp(n, "combatsealballshootr") == 0)
        g_shots[1].fetch_add(1, std::memory_order_relaxed);
    else if (std::strcmp(n, "combatshootboth") == 0 || std::strcmp(n, "combatshootbothnotarget") == 0) {
        g_shots[0].fetch_add(1, std::memory_order_relaxed);
        g_shots[1].fetch_add(1, std::memory_order_relaxed);
    } else if (std::strcmp(n, "heavypunch") == 0) g_heavy.fetch_add(1, std::memory_order_relaxed);
    else if (std::strcmp(n, "step_sound") == 0) g_steps.fetch_add(1, std::memory_order_relaxed);
    else if (std::strcmp(n, "counterstart") == 0) g_counters.fetch_add(1, std::memory_order_relaxed);
    return false;
}

// ---- the target by hand: SelectTarget 0x2d7934 (player vtable slot +0x7c, word at 0x12fa50c), r0 the player; it runs
// every step of his update (report_combat.md session 13, part 1). Its own idiom for "this one" (0x2e2fa8/0x2e2fb0,
// 0x32c92c/0x32c934): the setter 0x1f843c(K = [player+0x164], the enemy's id [E+0x18]) (stores K+0x80, refreshes the
// other listed enemies if it changed), then byte player+0x51c = 1 (SelectTarget's own path b keeps a target while it is
// set). The attack state takes K+0x80 as it begins (0x2af728), and the web shot's events end their lines on it, so the
// line must be set before X or B: motion.cpp's lines start on the fist's way out.
// Enemies: his own std::set at player+0x554 (header; root +0x558, leftmost +0x55c, count +0x564; a node's left +8,
// right +0xc, its enemy +0x10), the picker 0x2d6f9c's filter: (+0x14c & 0x40), (+0x14c & 0x80), !(+0x2fc & 2); dead
// byte +0x280 (0x2af424); position +0x20 (world, game units, z up); in the air byte +0x31c.
constexpr std::uint32_t kSetter = 0x1f843c;
constexpr int kMaxEnemies = 64;

// One kind's search: the cone (radians off the line, widened by a body's half width), the farthest.
struct AimRule {
    float cone, max_dist, radius;
};
constexpr AimRule kPunchRule{0.45f, 1000.0f, 45.0f};  // the game zips to an enemy 10 m off for a blow
constexpr AimRule kWebRule{0.30f, 3000.0f, 45.0f};    // the web reaches as far as the air enemies' search (3000)

// The live enemies of his set: their aim points (land: the position + 1 m, the chest; air: the position) and pointers.
int read_enemies(std::uint32_t player, float (*pts)[3], std::uint32_t* who) {
    const std::uint32_t header = player + 0x554;
    const std::uint32_t count = rd(player + 0x564);
    if (count > static_cast<std::uint32_t>(kMaxEnemies)) return -1;
    if (count == 0) return 0;
    std::uint32_t stack[kMaxEnemies];
    int sp = 0, seen = 0, n = 0;
    const std::uint32_t root = rd(player + 0x558);
    if (root == 0 || root == header || (root & 3u) != 0) return -1;
    stack[sp++] = root;
    while (sp > 0) {
        const std::uint32_t node = stack[--sp];
        if (++seen > static_cast<int>(count)) return -1;  // more nodes than the count: not a tree as read
        const std::uint32_t e = rd(node + 0x10);
        const std::uint32_t l = rd(node + 8), rt = rd(node + 0xc);
        for (std::uint32_t c : {l, rt}) {
            if (c == 0) continue;
            if (c == header || (c & 3u) != 0 || sp >= kMaxEnemies) return -1;
            stack[sp++] = c;
        }
        if (e == 0) continue;
        if ((e & 3u) != 0) return -1;
        const std::uint32_t flags = rd(e + 0x14c);
        if ((flags & 0x40u) == 0 || (flags & 0x80u) == 0 || (rd(e + 0x2fc) & 2u) != 0 || rd8(e + 0x280) != 0) continue;
        const float x = guest::read_f32(e + 0x20), y = guest::read_f32(e + 0x24), z = guest::read_f32(e + 0x28);
        const bool air = rd8(e + 0x31c) != 0;
        pts[n][0] = x;
        pts[n][1] = y;
        pts[n][2] = z + (air ? 0.0f : 100.0f);
        who[n] = e;
        n++;
    }
    return seen == static_cast<int>(count) ? n : -1;
}

bool select_target_hook(Cpu& cpu) {
    g_stats.select_calls++;
    const bool any = g_aim[0].kind != kAimNone || g_aim[1].kind != kAimNone;
    if (!any || g_host.cpu_call == nullptr) return false;
    // 0.6.0: the last run of this version crashed in the setter's call: the game picks its own target this run
    static const bool s_blocked = crash::last_crash_in(crash::kPhaseAimCall);
    if (s_blocked) {
        TVR_LOG_LIMITED(1, kWarn, "vr: aiming by hand is off this run: the last run crashed in the game's target setter");
        return false;
    }
    const std::uint32_t player = guest_regs(cpu)[0];
    if (!is_player(player, 0x7c, 0x2d7934)) return false;
    const std::uint32_t k = rd(player + 0x164);
    if (k == 0) return false;
    const OwnedView ov = engine_camera_owned();
    if (!ov.valid || ov.frame < g_aim_frame - 2) {
        g_stats.no_owned_eye++;
        return false;
    }
    float pts[kMaxEnemies][3];
    std::uint32_t who[kMaxEnemies];
    const int n = read_enemies(player, pts, who);
    if (n < 0) {
        g_stats.bad_set++;
        return false;
    }
    g_stats.last_count = n;
    // a fist on its way out first (the blow is coming now), then a web hand
    int best = -1, best_hand = -1, best_kind = 0;
    for (int kind : {static_cast<int>(kAimPunch), static_cast<int>(kAimWeb)}) {
        for (int h = 0; h < 2 && best < 0; h++) {
            const CombatAim& a = g_aim[h];
            if (a.kind != kind) continue;
            const AimRule& rule = kind == kAimPunch ? kPunchRule : kWebRule;
            const float o[3] = {ov.eye[0] + a.from_eye[0], ov.eye[1] + a.from_eye[1], ov.eye[2] + a.from_eye[2]};
            const int i = pick_along_line(o, a.dir, pts, n, rule.cone, rule.max_dist, rule.radius);
            if (i >= 0) {
                best = i;
                best_hand = h;
                best_kind = kind;
            }
        }
        if (best >= 0) break;
    }
    if (best < 0) {
        g_stats.none_on_line++;
        return false;
    }
    const std::uint32_t id = rd(who[best] + 0x18);
    if (rd(k + 0x80) != id) {
        // the game's own setter, on a nested guest CPU (Cpu::call is static: target, arguments, count; report_combat.md
        // session 16, finding 2; core/host.h types it so since 0.6.0)
        using CallFn = std::uint32_t (*)(std::uint32_t, const std::uint32_t*, unsigned long);
        const auto call = reinterpret_cast<CallFn>(g_host.cpu_call);
        const std::uint32_t args[2] = {k, id};
        {
            crash::Phase phase(crash::kPhaseAimCall);
            call(kSetter + kBias, args, 2);
        }
        g_stats.set_calls++;
        if (rd(k + 0x80) != id) return false;  // it did not take: the game picks as it would
    }
    if (auto* lock = guest_ptr<std::uint8_t>(player + 0x51c)) *lock = 1;
    g_stats.aimed++;
    g_aimed_id.store(static_cast<int>(id), std::memory_order_relaxed);
    g_aimed_kind.store(best_kind, std::memory_order_relaxed);
    g_aimed_hand.store(best_hand, std::memory_order_relaxed);
    return true;  // SelectTarget skipped: the port's pick stands
}

// The hooks, by guest address (the game's ARM32 binary libtasm2arm32.so as RedMemories ship it; addresses as the ELF
// has them, Ghidra's FUN_ names are 0x10000 more). Each is checked against the instruction words expected there before
// it goes in (a different binary: the hook stays out and the log says so). Each is an AOT function entry
// (tools/hook_check.py checks it against libtasm2aot.so's table: anything else turns the AOT engine off).
std::vector<guest::HookSpec> make_list() {
    std::vector<guest::HookSpec> list;
    // first person by the game's own camera (engine_camera.h): the entry of the camera's matrix builder 0x7b7ae8
    // (mov r3, #832; push {r4-r7, lr}), an AOT function reached through the runtime's table by all its callers. It
    // replaces 0.5.0's hooks in the suit setup (0x2ed3fc and its entry 0x2ed03c), which never ran in play: the head
    // comes from the player's own Bip001_Head joint now (player.h).
    list.push_back({0x7b7ae8, "camera matrices (first person)", &engine_camera_hook, 0xe3a03d0d, 0xe92d40f0});
    // "things de-rendering" (report_cull.md, session 16): the scene manager's draw (ldr r3, [r0]; push {r4-r11, lr}):
    // its culling pass (r2 0) gets the camera built from the eyes before its occluders and cullers run
    list.push_back({0x4f7d98, "scene draw (culling from the eyes)", &engine_camera_scene_hook, 0xe5903000, 0xe92d4ff0});
    // the occluder update (ldrb r3, [r0, #0x38]; push {r4-r11, lr}): a check only, it logs where the camera stands
    list.push_back({0x163384, "occluder update (check)", &engine_camera_occluder_hook, 0xe5d03038, 0xe92d4ff0});
    // haptics: his blows landing, and the blows he takes (push {r4-r11, lr}; sub sp, sp, #N)
    list.push_back({0x2be7fc, "player hit landed", &hit_given_hook, 0xe92d4ff0, 0xe24dd08c});
    list.push_back({0x2e2fd4, "player hurt", &hit_taken_hook, 0xe92d4ff0, 0xe24dd054});
    // the spider-sense warning (push {r4-r6, lr}; mov r4, r0)
    list.push_back({0x27eaac, "spider-sense shown", &spider_sense_hook, 0xe92d4070, 0xe1a04000});
    // ... and the other ways its icon comes up (notes/swarm/report_spidersense.md): an enemy's "VoidHint" (every
    // dodge hint; ldr r3, [pc, #0x158]; ldr r0, [r0, #0x2fc]), message 0xd2's show (cmp r1, #0; push {r4-r9, lr},
    // called right after it), message 0xd8's (its icons' reset 0x27eb98 called from 0x326ca0: push {r4, lr}; mov r4, r0)
    list.push_back({0x27ec70, "spider-sense (dodge hint)", &spider_sense_hook, 0xe59f3158, 0xe59022fc});
    list.push_back({0x2b7f7c, "spider-sense (enemy message 0xd2)", &spider_sense_hook, 0xe3510000, 0xe92d43f0});
    list.push_back({0x27eb98, "spider-sense (enemy message 0xd8, icons reset)", &icons_reset_hook, 0xe92d4010, 0xe1a04000});
    // his web leaves the hand you see: the web line's update (push {r4-r6, lr}; mov r4, r0), r0 the line
    list.push_back({0x2c313c, "web line update (web from the hand)", &engine_camera_web_hook, 0xe92d4070, 0xe1a04000});
    // 0.6.1 the web pull up out of a swing (CanMCDoStraightUpJump; push {r4-r8, lr}; mov r5, r0)
    list.push_back({0x2da5a0, "web pull up (StraightUp check)", &straight_up_hook, 0xe92d41f0, 0xe1a05000});
    // the HUD's world markers on the panel by the eyes in first person (push {r4-r9, lr}; mov r4, r0 / push {r4-r11,
    // lr}; mov r5, r0)
    list.push_back({0x7b6c48, "HUD marker projection", &engine_camera_marker_hook, 0xe92d43f0, 0xe1a04000});
    list.push_back({0x18c3bc, "HUD edge marker projection", &engine_camera_marker_edge_hook, 0xe92d4ff0, 0xe1a05000});
    // the objective's 3D arrow, left out in first person (push {r4-r11, lr}; mov r4, r0)
    list.push_back({0x333e30, "objective 3D arrow", &engine_camera_arrow_hook, 0xe92d4ff0, 0xe1a04000});
    // the game's own profile values from the port's Performance options (game_options.h): the selected profile's
    // lookups, reached by a tail branch from GameOptions::GetBool / GetInt / GetFloat (RedMemories hook those
    // getters themselves). Entries: push {r4-r10, lr}; mov r10, r2 / add r9, r0, #28.
    list.push_back({0x634a24, "game option (bool)", &option_bool_hook, 0xe92d47f0, 0xe1a0a002});
    list.push_back({0x633c38, "game option (int)", &option_int_hook, 0xe92d47f0, 0xe1a0a002});
    list.push_back({0x634330, "game option (float)", &option_float_hook, 0xe92d47f0, 0xe280901c});
    // motion combat (0.6.0): the target by hand (push {r4-r11, lr}; mov r5, r0) and his animation events for haptics
    // at their true moment (push {r4-r11, lr}; mov r4, r0)
    list.push_back({0x2d7934, "target pick (SelectTarget, aimed by hand)", &select_target_hook, 0xe92d4ff0, 0xe1a05000});
    list.push_back({0x2f1f38, "his animation events (haptics)", &anim_event_hook, 0xe92d4ff0, 0xe1a04000});
    // 0.6.4 Physics swinging: the swing hangs from his web's end (the Swing state's enter; push {r4-r11, lr}; mov r1, #0)
    list.push_back({0x2ef280, "swing pivot (the web's end)", &swing_enter_hook, 0xe92d4ff0, 0xe3a01000});
    // ... and its rope reeled in (the Swing state's update; push {r4-r11, lr}; mov r7, r0)
    list.push_back({0x2dae3c, "swing rope (reeled in)", &swing_update_hook, 0xe92d4ff0, 0xe1a07000});
    // 0.6.4 the port's slow motion and the game's own sounds, asked at the game's slow-motion update, once a step (push
    // {r4-r6, lr}; ldr r5, [pc, #0xe8])
    list.push_back({0x331168, "slow motion (Spider-Sense), the game's sounds", &spidey_slowmo_hook, 0xe92d4070, 0xe59f50e8});
    return list;
}

}  // namespace

const std::vector<guest::HookSpec>& game_hook_list() {
    static const std::vector<guest::HookSpec> list = make_list();
    return list;
}

void set_swing_hand(int port_hand) {
    g_swing_hand_want.store(port_hand == 0 || port_hand == 1 ? port_hand : -1, std::memory_order_relaxed);
}

long swing_hands_set() { return g_swing_hands_set.exchange(0, std::memory_order_relaxed); }

// 0.6.2: one yes per gesture (the 0.6.1 log: 1 gesture, 29 yeses: it was set again every frame for 0.8 s)
void set_web_pull(double until_seconds, double now_seconds) {
    static double s_until = 0;
    if (until_seconds != s_until) {
        s_until = until_seconds;
        g_web_pull_used.store(false, std::memory_order_relaxed);
    }
    g_web_pull.store(until_seconds > now_seconds && !g_web_pull_used.load(std::memory_order_relaxed),
                     std::memory_order_relaxed);
}

long web_pulls_given() { return g_web_pulls.exchange(0, std::memory_order_relaxed); }

void set_swing_anchor(bool on, const float world[3]) {
    bool ok = on && world != nullptr;
    for (int i = 0; ok && i < 3; i++) ok = std::isfinite(world[i]) && std::fabs(world[i]) < 1e7f;
    if (ok) {
        for (int i = 0; i < 3; i++) g_anchor[i].store(world[i], std::memory_order_relaxed);
    }
    g_anchor_on.store(ok, std::memory_order_relaxed);
}

// 0.6.4 the web line's update (engine_camera_web_hook calls this first, r0 the line W): his swing line (the one the
// swing's web shot 0x2ef080 keeps at player+0x420, right hand, or +0x424, left) while the game swings him on the port's
// anchor: its end point W+0x2f4..+0x2fc (floats 0x2ef080 itself writes) put there too, so the game's own line ends where
// his web holds. Whether the line's drawn end follows W+0x2f4 (its end node W+0x30c) is not known: counted.
void swing_anchor_line(std::uint32_t web) {
    float a[3];
    if (web == 0 || !anchor_now(a)) return;
    const std::uint32_t player = rd(0x134f4b0 + kBias);
    if (player == 0 || (web != rd(player + 0x420) && web != rd(player + 0x424))) return;
    const std::uint32_t state = rd(web + 0x310);
    if (state != 1 && state != 2) return;
    float* end = guest_ptr<float>(web + 0x2f4);
    if (end == nullptr) return;
    for (int i = 0; i < 3; i++) end[i] = a[i];
    g_anchor_lines.fetch_add(1, std::memory_order_relaxed);
}

void set_swing_reel(float units_per_second, float least_units) {
    const bool ok = std::isfinite(units_per_second) && std::isfinite(least_units) && units_per_second > 0 && least_units > 0;
    g_reel_least.store(ok ? least_units : 0.0f, std::memory_order_relaxed);
    g_reel_rate.store(ok ? std::min(units_per_second, 3000.0f) : 0.0f, std::memory_order_relaxed);
}

SwingAnchorStats swing_anchor_stats() {
    SwingAnchorStats s;
    s.enters = g_swing_enters.exchange(0, std::memory_order_relaxed);
    s.pivots = g_anchor_pivots.exchange(0, std::memory_order_relaxed);
    s.lines = g_anchor_lines.exchange(0, std::memory_order_relaxed);
    s.refused = g_anchor_refused.exchange(0, std::memory_order_relaxed);
    s.rope_units = g_anchor_rope.load(std::memory_order_relaxed);
    s.reeled_units = g_reeled.exchange(0, std::memory_order_relaxed);
    s.least_units = g_reel_shortest.exchange(0, std::memory_order_relaxed);
    return s;
}

bool hud_a_prompt(bool& finisher) {
    finisher = false;
    const auto word = [](std::uint32_t a, std::uint32_t& out) {
        const std::uint32_t* p = a != 0 ? guest_ptr<const std::uint32_t>(a) : nullptr;
        if (p == nullptr) return false;
        out = *p;
        return out != 0;
    };
    std::uint32_t mgr = 0, state = 0, hud = 0, list = 0;
    if (!word(0x134edb8 + kBias, mgr)) return false;
    const std::int32_t* idx = guest_ptr<const std::int32_t>(mgr + 0x64);
    if (idx == nullptr || *idx < 0 || *idx > 64) return false;
    if (!word(mgr + (static_cast<std::uint32_t>(*idx) + 0xc) * 4, state) || !word(state + 0x24, hud) ||
        !word(hud + 0xc, list)) {
        return false;
    }
    static constexpr int kA[] = {2, 3, 18, 0, 1, 4, 6, 9, 14, 17};
    bool any = false;
    for (const int i : kA) {
        std::uint32_t button = 0;
        if (!word(list + 4u * static_cast<std::uint32_t>(i), button)) continue;
        const std::uint8_t* b = guest_ptr<const std::uint8_t>(button + 0x10);
        if (b == nullptr || b[0] == 0 || b[1] == 0) continue;  // +0x10 shown, +0x11 enabled
        any = true;
        if (i == 18) finisher = true;
    }
    return any;
}

GameEvents take_game_events() {
    GameEvents e;
    e.hits_given = g_hits_given.exchange(0, std::memory_order_relaxed);
    e.hits_taken = g_hits_taken.exchange(0, std::memory_order_relaxed);
    e.spider_sense = g_spider_sense.exchange(0, std::memory_order_relaxed);
    e.landings = g_landings.exchange(0, std::memory_order_relaxed);
    e.swing_webs = g_swing_webs.exchange(0, std::memory_order_relaxed);
    e.shots[0] = g_shots[0].exchange(0, std::memory_order_relaxed);
    e.shots[1] = g_shots[1].exchange(0, std::memory_order_relaxed);
    e.heavy_punches = g_heavy.exchange(0, std::memory_order_relaxed);
    e.steps = g_steps.exchange(0, std::memory_order_relaxed);
    e.counters = g_counters.exchange(0, std::memory_order_relaxed);
    e.aimed_id = g_aimed_id.exchange(-1, std::memory_order_relaxed);
    e.aimed_kind = g_aimed_kind.exchange(0, std::memory_order_relaxed);
    e.aimed_hand = g_aimed_hand.exchange(-1, std::memory_order_relaxed);
    e.web_fired = e.swing_webs > 0 || e.shots[0] > 0 || e.shots[1] > 0;
    return e;
}

void combat_aim(const CombatAim aim[2], long frame) {
    for (int h = 0; h < 2; h++) {
        g_aim[h] = aim != nullptr ? aim[h] : CombatAim{};
        if (g_aim[h].kind != kAimPunch && g_aim[h].kind != kAimWeb) g_aim[h].kind = kAimNone;
    }
    g_aim_frame = frame;
}

CombatStats combat_stats() { return g_stats; }

}  // namespace tvr
