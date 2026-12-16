// SPDX-License-Identifier: GPL-3.0-or-later
// The minimap's pure parts (vr/minimap.h): the game's map lookup (0x413130 / 0x51e2e4) over trees laid out in a fake
// guest memory, the near-objective hysteresis and fade, the wrist's disc and its glance.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <unordered_map>
#include <vector>

#include "vr/minimap.h"

using namespace tvr::minimap;
using quest::Vec3;

namespace {
int g_bad = 0;
void check(bool ok, const char* what, double v = 0) {
    if (!ok) {
        g_bad++;
        if (g_bad < 40) std::printf("FAIL: %s (%g)\n", what, v);
    }
}

// ---- a guest memory of 32-bit words; a read of an address never written fails
struct Memory {
    std::unordered_map<std::uint32_t, std::uint32_t> words;
    bool operator()(std::uint32_t a, std::uint32_t& v) const {
        const auto it = words.find(a);
        if (it == words.end()) return false;
        v = it->second;
        return true;
    }
};

// A binary search tree in libstdc++'s node layout (left +8, right +0xc, key +0x10, value +0x14) under a header.
struct Tree {
    Memory mem;
    std::uint32_t header = 0x200000, root = 0, next = 0x300000;
    std::uint32_t node_of(std::int32_t key, std::uint32_t value) {
        const std::uint32_t n = next;
        next += 0x40;
        mem.words[n + 0] = 0;           // colour
        mem.words[n + 4] = 0;           // parent (unused by the lookup)
        mem.words[n + kNodeLeft] = 0;
        mem.words[n + kNodeRight] = 0;
        mem.words[n + kNodeKey] = static_cast<std::uint32_t>(key);
        mem.words[n + kNodeValue] = value;
        return n;
    }
    void insert(std::int32_t key, std::uint32_t value) {
        const std::uint32_t n = node_of(key, value);
        if (root == 0) {
            root = n;
            return;
        }
        std::uint32_t at = root;
        for (;;) {
            const std::int32_t k = static_cast<std::int32_t>(mem.words[at + kNodeKey]);
            const std::uint32_t slot = at + (key < k ? kNodeLeft : kNodeRight);
            if (mem.words[slot] == 0) {
                mem.words[slot] = n;
                return;
            }
            at = mem.words[slot];
        }
    }
};

// The game's 0x413130 instruction by instruction (ldr r0,[r3,#8] .. ldrge r0,[r2,#0x14]): `best` r2, `node` r0.
std::uint32_t game_lookup(const Memory& m, std::uint32_t header, std::uint32_t root, std::int32_t id) {
    std::uint32_t r0 = root, r2 = header;
    if (r0 == 0) return 0;
    do {
        const std::int32_t r3 = static_cast<std::int32_t>(m.words.at(r0 + 0x10));
        if (id <= r3) {  // cmp r1, r3; movle r2, r0; ldrle r0, [r0, #8]
            r2 = r0;
            r0 = m.words.at(r0 + 8);
        } else {         // ldrgt r0, [r0, #0xc]
            r0 = m.words.at(r0 + 0xc);
        }
    } while (r0 != 0);
    if (r2 == header) return 0;
    const std::int32_t r3 = static_cast<std::int32_t>(m.words.at(r2 + 0x10));
    return id >= r3 ? m.words.at(r2 + 0x14) : 0;  // cmp r1, r3; ldrge r0, [r2, #0x14] (r0 is 0 here)
}

void test_map() {
    // empty, one, absent, signed keys
    Tree t;
    std::uint32_t v = 7;
    check(map_find(t.mem, t.header, 0, 5, v) == 0 && v == 0, "an empty map finds nothing");
    t.insert(5, 0x1111);
    t.insert(-150, 0x2222);
    t.insert(-101, 0x3333);
    t.insert(40, 0x4444);
    t.insert(-1, 0);  // an entry whose value is null
    check(map_find(t.mem, t.header, t.root, 5, v) == 1 && v == 0x1111, "finds 5");
    check(map_find(t.mem, t.header, t.root, -150, v) == 1 && v == 0x2222, "finds -150 (signed)");
    check(map_find(t.mem, t.header, t.root, -101, v) == 1 && v == 0x3333, "finds -101");
    check(map_find(t.mem, t.header, t.root, 40, v) == 1 && v == 0x4444, "finds 40");
    check(map_find(t.mem, t.header, t.root, 6, v) == 0, "6 is not there (between)");
    check(map_find(t.mem, t.header, t.root, 41, v) == 0, "41 is not there (above all)");
    check(map_find(t.mem, t.header, t.root, -200, v) == 0, "-200 is not there (below all)");
    check(map_find(t.mem, t.header, t.root, -1, v) == 0, "a null value is no entity");
    // a read that fails, a loop
    Tree u = t;
    u.mem.words.erase(u.root + kNodeKey);
    check(map_find(u.mem, u.header, u.root, 5, v) == -1, "an unreadable node is unread");
    Tree w;
    w.insert(10, 1);
    w.mem.words[w.root + kNodeLeft] = w.root;  // a loop: bounded, never hangs
    check(map_find(w.mem, w.header, w.root, 3, v) == -1, "a looping tree is unread");
    w.mem.words[w.root + kNodeLeft] = w.header;  // into the header
    check(map_find(w.mem, w.header, w.root, 3, v) == -1, "a tree into its header is unread");
    check(map_find(t.mem, t.header, 0x7777, 5, v) == -1, "a root never written is unread");
    // against the game's own code over random trees
    std::mt19937 rng(11);
    int compared = 0;
    for (int trial = 0; trial < 40; trial++) {
        Tree r;
        std::vector<std::int32_t> keys;
        for (int i = 0; i < 150; i++) keys.push_back(static_cast<std::int32_t>(rng() % 2001) - 1000);
        std::sort(keys.begin(), keys.end());
        keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
        std::shuffle(keys.begin(), keys.end(), rng);
        for (std::size_t i = 0; i < keys.size(); i++) r.insert(keys[i], 0x500000u + static_cast<std::uint32_t>(i) * 4);
        for (std::int32_t id = -1010; id <= 1010; id += 7) {
            std::uint32_t got = 0;
            const int f = map_find(r.mem, r.header, r.root, id, got);
            const std::uint32_t want = game_lookup(r.mem, r.header, r.root, id);
            check(f >= 0 && (f == 1 ? got : 0u) == want, "the walk answers as the game's 0x413130", id);
            compared++;
        }
    }
    check(compared > 10000, "compared enough", compared);
}

void test_near() {
    NearObjective n;
    check(n.alpha == 1.0f && n.near, "starts shown, as the game");
    float a = 1;
    for (int i = 0; i < 5; i++) a = n.update(0.05f, Seen::kKnown, 300, false);
    check(a > 0.3f && a < 0.5f, "fading out over 0.4 s (0.25 s in)", a);
    for (int i = 0; i < 4; i++) a = n.update(0.05f, Seen::kKnown, 300, false);
    check(a == 0.0f && !n.near, "gone after 0.4 s far away", a);
    for (int i = 0; i < 20; i++) a = n.update(0.05f, Seen::kKnown, 140, false);
    check(a == 0.0f, "140 m: still hidden (between 120 and 160)", a);
    a = n.update(0.05f, Seen::kKnown, 119, false);
    check(n.near && a > 0.1f && a < 0.15f, "119 m: shows, fading in", a);
    for (int i = 0; i < 10; i++) a = n.update(0.05f, Seen::kKnown, 150, false);
    check(a == 1.0f && n.near, "150 m: stays shown (between)", a);
    a = n.update(0.05f, Seen::kKnown, 161, false);
    check(!n.near && a < 1.0f, "161 m: hides", a);
    for (int i = 0; i < 20; i++) a = n.update(0.05f, Seen::kKnown, 500, true);
    check(a == 1.0f, "a fight shows it far away", a);
    for (int i = 0; i < 20; i++) a = n.update(0.05f, Seen::kKnown, 500, false);
    check(a == 0.0f, "the fight over: hidden again", a);
    for (int i = 0; i < 20; i++) a = n.update(0.05f, Seen::kUnread, -1, false);
    check(a == 1.0f, "unread: shown (a broken read never hides the game's map)", a);
    for (int i = 0; i < 20; i++) a = n.update(0.05f, Seen::kNone, -1, false);
    check(a == 0.0f, "no objective: hidden", a);
    for (int i = 0; i < 20; i++) a = n.update(0.05f, Seen::kKnown, NAN, false);
    check(a == 0.0f, "a distance not a number changes nothing", a);
    a = n.update(5.0f, Seen::kKnown, 10, false);
    check(a > 0.2f && a < 0.3f, "a long frame steps at most 0.1 s", a);
    a = n.update(NAN, Seen::kKnown, 10, false);
    check(std::isfinite(a), "a frame time not a number", a);
}

// The head at the origin looking along -z (y up); a hand `at` (metres), its fingers along `fingers`, the back of the
// hand along `back`.
float dotv(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 unitv(Vec3 a) { return a * (1.0f / quest::length(a)); }

// A hand held so the disc on its forearm looks back at the eyes: the back of the hand away from them (palm up).
WristDisc facing_disc(Vec3 wrist) {
    const Vec3 back = unitv(wrist);                 // out of the back of the hand: away from the eyes
    Vec3 fingers = unitv(Vec3{0.3f, 0.2f, -1.0f});  // forward
    fingers = unitv(fingers - back * dotv(fingers, back));
    return wrist_disc(wrist, fingers, back);
}

void test_disc() {
    const Vec3 wrist{0.05f, -0.30f, -0.35f}, fingers{0, 0, -1}, back{0, -1, 0};  // palm up, fingers ahead
    const WristDisc d = wrist_disc(wrist, fingers, back);
    check(d.valid, "a disc");
    check(std::fabs(d.z.y - 1.0f) < 1e-5f, "it faces out of the palm's side (up)", d.z.y);
    check(std::fabs(d.y.z + 1.0f) < 1e-5f, "its top toward the fingers", d.y.z);
    check(std::fabs(d.centre.z - (wrist.z + kWristUpArm)) < 1e-5f, "up the forearm from the wrist", d.centre.z);
    check(std::fabs(d.centre.y - (wrist.y + kWristOut)) < 1e-5f, "on the forearm's underside", d.centre.y);
    const quest::Pose p = d.pose();
    const Vec3 z = quest::rotate(p.orientation, Vec3{0, 0, 1}), y = quest::rotate(p.orientation, Vec3{0, 1, 0});
    const Vec3 x = quest::rotate(p.orientation, Vec3{1, 0, 0});
    check(dotv(z, d.z) > 0.9999f && dotv(y, d.y) > 0.9999f && dotv(x, d.x) > 0.9999f, "the pose has its axes");
    check(std::fabs(dotv(d.x, d.y)) < 1e-5f && std::fabs(dotv(d.x, d.z)) < 1e-5f, "orthonormal");
    check(!wrist_disc(wrist, Vec3{0, 0, 0}, back).valid, "no fingers: no disc");
    check(!wrist_disc(wrist, back, back).valid, "fingers along the back: no disc");
}

void test_glance() {
    const Vec3 eye{0, 0, 0}, ahead{0, 0, -1};
    const Vec3 at{0.02f, -0.22f, -0.32f};  // below the eyes, in front
    const WristDisc d = facing_disc(at);
    const Vec3 look = unitv(d.centre);     // looking straight at the disc
    float deg = 0;
    check(glanced(d, eye, look, kLookEnterDeg, kFacingEnter, &deg) && deg < 2.0f, "looked at, facing: glanced", deg);
    check(!glanced(d, eye, ahead, kLookEnterDeg, kFacingEnter, &deg), "looking ahead (it is ~35 deg down): no", deg);
    // palm down: the back of the hand to the eyes
    const Vec3 fingers = unitv(Vec3{0.3f, 0.2f, -1.0f});
    const WristDisc down = wrist_disc(at, unitv(fingers - unitv(at) * dotv(fingers, unitv(at))), unitv(at) * -1.0f);
    check(!glanced(down, eye, look, kLookEnterDeg, kFacingEnter), "palm down: no");
    // 30 degrees off the view: not to begin with, but kept
    const float r = 30.0f / 57.29578f;
    const Vec3 dir = unitv(d.centre - eye);
    const Vec3 side = unitv(Vec3{-dir.z, 0, dir.x});
    const Vec3 off = unitv(dir * std::cos(r) + side * std::sin(r));
    check(!glanced(d, eye, off, kLookEnterDeg, kFacingEnter), "30 deg off: does not begin");
    check(glanced(d, eye, off, kLookStayDeg, kFacingStay), "30 deg off: stays");
    // too far, too near
    check(!glanced(facing_disc(Vec3{0, -0.6f, -1.4f}), eye, unitv(Vec3{0, -0.6f, -1.4f}), 25, 0.55f), "1.5 m: no");
    check(!glanced(facing_disc(Vec3{0, -0.02f, -0.05f}), eye, unitv(Vec3{0, -0.02f, -0.05f}), 25, 0.55f), "5 cm: no");

    // over time: shown after 0.2 s, kept through a short look away, gone after 0.2 s away, fading
    WristGlance g;
    WristDisc both[2] = {d, WristDisc{}};
    for (int i = 0; i < 3; i++) g.update(0.05f, both, eye, look);
    check(!g.shown && g.alpha == 0.0f, "0.15 s: not yet");
    g.update(0.05f, both, eye, look);
    check(g.shown && g.hand == 0 && g.glances == 1, "0.2 s: shown on the left");
    for (int i = 0; i < 3; i++) g.update(0.05f, both, eye, look);
    check(g.alpha == 1.0f, "faded in within 0.15 s", g.alpha);
    for (int i = 0; i < 3; i++) g.update(0.05f, both, eye, ahead);
    check(g.shown, "0.15 s away: kept");
    g.update(0.05f, both, eye, look);
    check(g.shown && g.away == 0.0f, "back: kept, the time away forgotten");
    for (int i = 0; i < 4; i++) g.update(0.05f, both, eye, ahead);
    check(!g.shown && g.hand == 0 && g.alpha < 1.0f, "0.2 s away: going, still on its wrist while it fades", g.alpha);
    for (int i = 0; i < 4; i++) g.update(0.05f, both, eye, ahead);
    check(g.alpha == 0.0f && g.hand == -1, "gone");
    // a glance broken before 0.2 s starts again
    for (int i = 0; i < 3; i++) g.update(0.05f, both, eye, look);
    g.update(0.05f, both, eye, ahead);
    for (int i = 0; i < 3; i++) g.update(0.05f, both, eye, look);
    check(!g.shown, "an interrupted glance starts its 0.2 s again");
    g.update(0.05f, both, eye, look);
    check(g.shown, "then shows");
    // both hands up: the one nearer the view's middle
    WristGlance two;
    const Vec3 left_at{-0.08f, -0.22f, -0.32f}, right_at{0.06f, -0.22f, -0.32f};
    WristDisc pair[2] = {facing_disc(left_at), facing_disc(right_at)};
    const Vec3 toward_right = unitv(pair[1].centre);
    for (int i = 0; i < 5; i++) two.update(0.05f, pair, eye, toward_right);
    check(two.shown && two.hand == 1, "the right, looked at, of both", two.hand);
    // the left looked at: the right keeps it (no hopping while it shows)
    for (int i = 0; i < 2; i++) two.update(0.05f, pair, eye, unitv(pair[0].centre));
    check(two.hand == 1, "stays on its hand while within 35 deg", two.hand);
}
}  // namespace

int main() {
    test_map();
    test_near();
    test_disc();
    test_glance();
    std::printf(g_bad == 0 ? "ALL PASS\n" : "%d FAILED\n", g_bad);
    return g_bad == 0 ? 0 : 1;
}
