// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: the city's people (civilians.h). The math (namespace civ) builds everywhere; the reads of the game's
// memory only on Android.
#include "vr/civilians.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#ifdef __ANDROID__
#include <sys/uio.h>
#include <unistd.h>

#include "core/host.h"
#include "core/log.h"
#include "vr/player.h"
#endif

namespace tvr {
namespace civ {
namespace {

float dot(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

void sub(const float a[3], const float b[3], float out[3]) {
    for (int i = 0; i < 3; i++) out[i] = a[i] - b[i];
}

float length(const float a[3]) { return std::sqrt(dot(a, a)); }

float distance(const float a[3], const float b[3]) {
    float d[3];
    sub(a, b, d);
    return length(d);
}

// `v` with the up part taken out; its length (0 when none).
float flatten(const float v[3], const float up[3], float out[3]) {
    const float u = dot(v, up);
    for (int i = 0; i < 3; i++) out[i] = v[i] - up[i] * u;
    return length(out);
}

bool finite3(const float v[3]) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }

constexpr long kStaleFrames = 6;

}  // namespace

float openness(const CivHand& h) {
    float sum = 0;
    for (int f = 1; f < 5; f++) sum += std::clamp(h.curl[f], 0.0f, 1.0f);
    return 1.0f - sum / 4.0f;
}

bool flat_forward(const float forward[3], const float up[3], float out[3]) {
    const float l = flatten(forward, up, out);
    if (!(l > 0.2f)) return false;
    for (int i = 0; i < 3; i++) out[i] /= l;
    return true;
}

bool raised_open_hand(const CivHand& h, const float eye[3], const float fwd_flat[3], const float up[3], float scale) {
    if (!h.valid || !(scale > 0) || !finite3(h.palm)) return false;
    if (openness(h) < kRaiseOpen) return false;
    float d[3];
    sub(h.palm, eye, d);
    if (dot(d, up) / scale < kRaiseHeight) return false;      // up about the eyes
    if (dot(d, fwd_flat) / scale < kRaiseAhead) return false; // not behind them
    if (dot(h.fingers, up) < kRaiseFingersUp) return false;   // fingers up
    if (-dot(h.back, fwd_flat) < kRaisePalmOut) return false; // the palm out, toward the people in front
    return true;
}

bool faces(const Track& t, const float target[3], const float up[3]) {
    float f[3], d[3], to[3];
    const float lf = flatten(t.facing, up, f);
    sub(target, t.pos, d);
    const float ld = flatten(d, up, to);
    if (!(lf > 1e-4f) || !(ld > 1e-3f)) return false;
    return dot(f, to) / (lf * ld) >= kFaceCos;
}

int pick_target(const State& s, const CivInput& in, const float fwd_flat[3], long frame) {
    int best = -1;
    float best_score = -1e9f;
    for (int i = 0; i < kMaxTracks; i++) {
        const Track& t = s.track[i];
        if (t.id == 0 || t.seen != frame) continue;
        float d[3], flat[3];
        sub(t.pos, in.player, d);
        if (length(d) >= kGreetRange) continue;
        if (std::fabs(dot(d, in.up)) >= kGreetVertical) continue;
        float e[3];
        sub(t.pos, in.eye, e);
        const float lf = flatten(e, in.up, flat);
        if (lf < kGreetNearest) continue;
        const float c = dot(flat, fwd_flat) / lf;
        if (c < kGreetCone) continue;
        if (!faces(t, in.player, in.up)) continue;
        const float score = c - 0.1f * lf / kGreetRange;
        if (score > best_score) {
            best_score = score;
            best = i;
        }
    }
    return best;
}

bool ped_hand_raised(const Track& t, int k, const float up[3]) {
    if (k < 0 || k > 1 || !t.joints || !t.hand_ok[k]) return false;
    float d[3];
    sub(t.hand[k], t.head, d);
    return dot(d, up) >= kPedHandUp;
}

bool cooldown_to_clear(int v) { return v > 0 && v <= kCooldownMost; }

Track* find_track(State& s, std::uint32_t id) {
    if (id == 0) return nullptr;
    for (int i = 0; i < kMaxTracks; i++) {
        if (s.track[i].id == id) return &s.track[i];
    }
    return nullptr;
}

Track* track_for(State& s, std::uint32_t id, long frame) {
    if (id == 0) return nullptr;
    if (Track* t = find_track(s, id)) return t;
    Track* free_slot = nullptr;
    for (int i = 0; i < kMaxTracks && free_slot == nullptr; i++) {
        Track& t = s.track[i];
        if (t.id == 0 || frame - t.seen > kStaleFrames) free_slot = &t;
    }
    if (free_slot == nullptr) return nullptr;
    *free_slot = Track{};
    free_slot->id = id;
    return free_slot;
}

void refresh(Track& t, const float pos[3], const float facing[3], int cooldown, double now, long frame) {
    const bool fresh = t.seen < 0 || frame - t.seen > kStaleFrames;
    const bool jumped = !fresh && distance(pos, t.pos) > kTeleport;
    if (fresh || jumped) {
        // a new person (or the pool's object given to another): nothing of the old one holds
        const std::uint32_t id = t.id;
        t = Track{};
        t.id = id;
    } else if (cooldown >= kRiseTo && cooldown - t.cooldown > kRiseFrom) {
        t.greet_began = now;  // 473 granted his greeting (the update only ever counts down)
    }
    std::copy(pos, pos + 3, t.pos);
    std::copy(facing, facing + 3, t.facing);
    t.cooldown = cooldown;
    t.seen = frame;
}

void idle(State& s) {
    for (int h = 0; h < 2; h++) {
        s.hand[h].raised_since = -1;
        s.hand[h].armed = true;
    }
    for (int i = 0; i < kMaxTracks; i++) s.track[i].contact[0] = s.track[i].contact[1] = false;
    s.pending = 0;
}

StepOut step(State& s, const CivInput& in, long frame) {
    StepOut out;
    if (!in.active) {
        idle(s);
        return out;
    }
    const double now = in.now;
    for (int i = 0; i < kMaxTracks; i++) {
        const Track& t = s.track[i];
        if (t.id != 0 && t.seen == frame && distance(t.pos, in.player) < kGreetRange) out.ev.nearby++;
    }
    // the answer: his greeting began after the raised hand cleared him
    if (s.pending != 0) {
        const Track* t = find_track(s, s.pending);
        if (t != nullptr && t->greet_began >= s.pending_at) {
            out.ev.answered[s.pending_hand] = true;
            s.pending = 0;
        } else if (t == nullptr || now - s.pending_at > kAnswerWindow) {
            s.pending = 0;
        }
    }
    // the greeting: a raised open hand held a moment
    float fwd[3];
    const bool fwd_ok = flat_forward(in.forward, in.up, fwd);
    for (int h = 0; h < 2; h++) {
        HandState& hs = s.hand[h];
        const bool raised = fwd_ok && raised_open_hand(in.hand[h], in.eye, fwd, in.up, in.scale);
        if (raised) {
            if (hs.raised_since < 0) hs.raised_since = now;
        } else {
            if (hs.raised_since >= 0) hs.lowered_since = now;
            hs.raised_since = -1;
            if (!hs.armed && now - hs.lowered_since >= kRearm) hs.armed = true;
        }
        if (!raised || !hs.armed || now - hs.raised_since < kRaiseHold || now - hs.last_greet < kHandRepeat) continue;
        const int idx = pick_target(s, in, fwd, frame);
        if (idx < 0) continue;  // nobody there: the hand stays armed while it is up
        Track& t = s.track[idx];
        out.ev.greeted[h] = true;
        hs.armed = false;
        hs.last_greet = now;
        if (out.clear_slot < 0 && cooldown_to_clear(t.cooldown) && now - t.greet_sent >= kResend) {
            out.clear_slot = idx;
            t.greet_sent = now;
        }
        s.pending = t.id;
        s.pending_hand = h;
        s.pending_at = now;
    }
    // the high five: an open palm meeting a greeting civilian's raised hand
    const float reach = kFiveReach * in.scale / 100.0f, leave = kFiveLeave * in.scale / 100.0f;
    for (int i = 0; i < kMaxTracks; i++) {
        Track& t = s.track[i];
        if (t.id == 0) continue;
        const bool greeting = t.seen == frame && t.joints && now - t.greet_began <= kGreetWindow;
        for (int h = 0; h < 2; h++) {
            const CivHand& ph = in.hand[h];
            if (!greeting || !ph.valid) {
                t.contact[h] = false;
                continue;
            }
            float best = 1e30f;
            int bk = -1;
            for (int k = 0; k < 2; k++) {
                if (!ped_hand_raised(t, k, in.up)) continue;
                const float d = distance(ph.palm, t.hand[k]);
                if (d < best) {
                    best = d;
                    bk = k;
                }
            }
            if (!t.contact[h]) {
                if (bk >= 0 && best < reach && openness(ph) >= kFiveOpen) {
                    t.contact[h] = true;
                    if (!out.ev.high_five[h] && now - t.high_fived >= kFiveRepeat) {
                        out.ev.high_five[h] = true;
                        std::copy(t.hand[bk], t.hand[bk] + 3, out.ev.five_at[h]);
                        t.high_fived = now;
                    }
                }
            } else if (bk < 0 || best > leave) {
                t.contact[h] = false;
            }
        }
    }
    return out;
}

}  // namespace civ

#ifdef __ANDROID__
namespace {

using namespace civ;

constexpr std::uint32_t kManagerGlobal = 0x134fc38;  // file address (+ kGameLoadBias)
constexpr std::uint32_t kLists[2] = {0x90, 0x9c};     // std::vector<Pedestrian*> {begin, end, capacity}
constexpr std::uint32_t kListMost = 64;
constexpr std::uint32_t kPedVtable = 0x12f6a48;       // file address (+ kGameLoadBias)
constexpr std::uint32_t kPedPos = 0x20;
constexpr std::uint32_t kPedRoot = 0x178;
constexpr std::uint32_t kPedFacing = 0x19c;
constexpr std::uint32_t kPedCooldown = 0x300;
constexpr std::uint32_t kPedBlock = kPedCooldown + 4;  // one read: the vtable .. the cooldown
// his model's scene nodes (player.cpp's, the game's walk 0x7549bc)
constexpr std::uint32_t kNodeName = 0xc;
constexpr std::uint32_t kNodeLink = 0x4;
constexpr std::uint32_t kNodeParent = 0xd0;
constexpr std::uint32_t kNodeChildren = 0xd4;
constexpr std::uint32_t kNodeAbsPos = 0x40;
constexpr std::uint32_t kNodeFlags = 0xf4;
constexpr int kWalkMost = 3000;
constexpr long kSearchEvery = 36;
const char* const kJointNames[3] = {"Bip001_Head", "Bip001_L_Hand", "Bip001_R_Hand"};

State g_state;
CivStats g_stats;
long g_frame = 0;

bool read_u32(std::uint32_t address, std::uint32_t& v) { return guest_read(address, &v, 4); }

bool read_pos(std::uint32_t node, float out[3]) {
    std::uint32_t flags = 0;
    if (!read_u32(node + kNodeFlags, flags) || (flags & 0x800u) != 0) return false;
    return guest_read(node + kNodeAbsPos, out, 12) && finite3(out);
}

// The node's name against the three joints': 0 head, 1 left hand, 2 right hand, -1 none.
int joint_of(std::uint32_t node) {
    std::uint32_t p = 0;
    if (!read_u32(node + kNodeName, p) || p == 0) return -1;
    char buf[16] = {};
    if (!guest_read(p, buf, 14) && !guest_read(p, buf, 12)) return -1;
    for (int j = 0; j < 3; j++) {
        if (std::memcmp(buf, kJointNames[j], std::strlen(kJointNames[j]) + 1) == 0) return j;
    }
    return -1;
}

bool name_is(std::uint32_t node, int j) { return node != 0 && joint_of(node) == j; }

// The game's walk, depth first from `root`, bounded; the three joints in one pass.
void find_joints(std::uint32_t root, std::uint32_t found[3]) {
    found[0] = found[1] = found[2] = 0;
    std::uint32_t node = root;
    for (int visited = 0; visited < kWalkMost && node != 0; visited++) {
        const int j = joint_of(node);
        if (j >= 0 && found[j] == 0) {
            found[j] = node;
            if (found[0] != 0 && found[1] != 0 && found[2] != 0) return;
        }
        std::uint32_t first = 0;
        if (read_u32(node + kNodeChildren, first) && first != 0 && first != node + kNodeChildren) {
            node = first - kNodeLink;
            continue;
        }
        for (int up = 0;; up++) {
            if (node == root || up > kWalkMost) return;
            std::uint32_t next = 0, parent = 0;
            if (!read_u32(node + kNodeLink, next) || !read_u32(node + kNodeParent, parent) || parent == 0) return;
            if (next != 0 && next != parent + kNodeChildren) {
                node = next - kNodeLink;
                break;
            }
            node = parent;
        }
    }
}

bool guest_write_u32(std::uint32_t address, std::uint32_t v) {
    auto* dst = guest_ptr<std::uint8_t>(address);
    if (dst == nullptr || address < 0x10000) return false;
    iovec local{&v, 4};
    iovec remote{dst, 4};
    return process_vm_writev(getpid(), &local, 1, &remote, 1, 0) == 4;
}

// His joints this frame (found once, names checked now and then).
void read_joints(Track& t, std::uint32_t root, int& searches) {
    if (root != t.root) {
        t.root = root;
        t.head_node = t.hand_node[0] = t.hand_node[1] = 0;
        t.searched = -100000;
    }
    t.joints = false;
    t.hand_ok[0] = t.hand_ok[1] = false;
    if (root == 0) return;
    if (t.head_node != 0 && g_frame - t.name_checked >= kSearchEvery) {
        t.name_checked = g_frame;
        if (!name_is(t.head_node, 0)) t.head_node = t.hand_node[0] = t.hand_node[1] = 0;
    }
    if ((t.head_node == 0 || (t.hand_node[0] == 0 && t.hand_node[1] == 0)) && g_frame - t.searched >= kSearchEvery &&
        searches < 1) {
        searches++;
        t.searched = g_frame;
        t.name_checked = g_frame;
        std::uint32_t found[3];
        find_joints(root, found);
        g_stats.joint_searches++;
        t.head_node = found[0];
        t.hand_node[0] = found[1];
        t.hand_node[1] = found[2];
        if (found[0] != 0 && (found[1] != 0 || found[2] != 0)) {
            g_stats.joints_found++;
            TVR_LOG_LIMITED(3, kInfo, "civ: a civilian 0x%08x, his model 0x%08x: head 0x%08x, hands 0x%08x 0x%08x", t.id,
                            root, found[0], found[1], found[2]);
        }
    }
    if (t.head_node == 0 || !read_pos(t.head_node, t.head) || distance(t.head, t.pos) > kJointReach) return;
    for (int k = 0; k < 2; k++) {
        t.hand_ok[k] = t.hand_node[k] != 0 && read_pos(t.hand_node[k], t.hand[k]) &&
                       distance(t.hand[k], t.pos) <= kJointReach;
    }
    t.joints = t.hand_ok[0] || t.hand_ok[1];
}

// The ids (guest addresses) read this frame, by track slot: the write goes to the one the step chose.
void read_pedestrians(const CivInput& in) {
    g_stats.listed = 0;
    g_stats.near = 0;
    std::uint32_t mgr = 0;
    if (!read_u32(kManagerGlobal + kGameLoadBias, mgr) || mgr == 0) return;  // no city (menus, loading, interiors)
    int searches = 0;
    static std::uint8_t block[kPedBlock];
    for (int l = 0; l < 2; l++) {
        std::uint32_t be[2] = {};
        if (!guest_read(mgr + kLists[l], be, 8)) {
            g_stats.bad_lists++;
            continue;
        }
        if (be[0] == be[1]) continue;  // empty
        if (be[0] == 0 || be[1] < be[0] || (be[0] & 3u) != 0 || ((be[1] - be[0]) & 3u) != 0 ||
            (be[1] - be[0]) / 4 > kListMost) {
            g_stats.bad_lists++;
            continue;
        }
        const std::uint32_t n = (be[1] - be[0]) / 4;
        std::uint32_t ptrs[kListMost] = {};
        if (!guest_read(be[0], ptrs, n * 4)) {
            g_stats.bad_lists++;
            continue;
        }
        for (std::uint32_t i = 0; i < n; i++) {
            const std::uint32_t p = ptrs[i];
            if (p == 0 || (p & 3u) != 0 || !guest_read(p, block, sizeof block)) {
                g_stats.not_pedestrians++;
                continue;
            }
            std::uint32_t vt = 0, root = 0;
            std::int32_t cooldown = 0;
            float pos[3], facing[3];
            std::memcpy(&vt, block, 4);
            std::memcpy(pos, block + kPedPos, 12);
            std::memcpy(&root, block + kPedRoot, 4);
            std::memcpy(facing, block + kPedFacing, 12);
            std::memcpy(&cooldown, block + kPedCooldown, 4);
            if (vt != kPedVtable + kGameLoadBias || cooldown < 0 || cooldown > kCooldownMost || !finite3(pos) ||
                !finite3(facing)) {
                g_stats.not_pedestrians++;
                continue;
            }
            Track* t = track_for(g_state, p, g_frame);
            if (t == nullptr || t->seen == g_frame) continue;  // full, or in both lists
            g_stats.listed++;
            refresh(*t, pos, facing, cooldown, in.now, g_frame);
            if (distance(t->pos, in.player) < kNear) {
                g_stats.near++;
                read_joints(*t, root, searches);
            } else {
                t->joints = false;  // his nodes stay cached (read_joints checks his root when he is near again)
            }
        }
    }
}

// His cooldown to 0, after reading his vtable and the value again this moment (the game's thread, between steps).
bool clear_cooldown(Track& t) {
    std::uint32_t vt = 0;
    std::int32_t v = 0;
    if (!read_u32(t.id, vt) || vt != kPedVtable + kGameLoadBias) return false;
    if (!guest_read(t.id + kPedCooldown, &v, 4) || !cooldown_to_clear(v)) return false;
    if (!guest_write_u32(t.id + kPedCooldown, 0)) return false;
    t.cooldown = 0;
    return true;
}

}  // namespace

CivilianEvents civilians_frame(const CivInput& in) {
    g_frame++;
    if (!in.active) {
        idle(g_state);
        return CivilianEvents{};
    }
    read_pedestrians(in);
    StepOut out = step(g_state, in, g_frame);
    for (int h = 0; h < 2; h++) {
        if (out.ev.greeted[h]) g_stats.greets++;
        if (out.ev.answered[h]) {
            g_stats.answered++;
            TVR_LOG_LIMITED(5, kInfo, "civ: a civilian answered a raised hand (%ld so far)", g_stats.answered);
        }
        if (out.ev.high_five[h]) {
            g_stats.high_fives++;
            TVR_LOG_LIMITED(5, kInfo, "civ: a high five (%s hand, %ld so far)", h == 0 ? "left" : "right",
                            g_stats.high_fives);
        }
    }
    if (out.clear_slot >= 0 && out.clear_slot < kMaxTracks) {
        Track& t = g_state.track[out.clear_slot];
        if (clear_cooldown(t)) {
            g_stats.cleared++;
            TVR_LOG_LIMITED(5, kInfo, "civ: a raised hand: civilian 0x%08x may greet again (cooldown cleared)", t.id);
        }
    }
    if (g_frame % 720 == 0) {
        TVR_LOG_LIMITED(400, kInfo,  // 0.6.0: an hour of play (it was 40: about 7 minutes)
                        "civ: %d listed, %d near, %d within 10 m; greets %ld (cleared %ld, answered %ld), high fives "
                        "%ld; joints %ld/%ld; bad lists %ld, not pedestrians %ld",
                        g_stats.listed, g_stats.near, out.ev.nearby, g_stats.greets, g_stats.cleared,
                        g_stats.answered, g_stats.high_fives, g_stats.joints_found, g_stats.joint_searches,
                        g_stats.bad_lists, g_stats.not_pedestrians);
    }
    return out.ev;
}

CivStats civilians_stats() { return g_stats; }
#endif

}  // namespace tvr
