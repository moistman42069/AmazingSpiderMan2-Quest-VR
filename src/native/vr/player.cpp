// SPDX-License-Identifier: GPL-3.0-or-later
#include "vr/player.h"

#include <sys/uio.h>
#include <unistd.h>

#include <cmath>
#include <cstring>

#include "core/log.h"

namespace tvr {
namespace {

constexpr std::uint32_t kPlayerGlobal = 0x134f4b0;  // the game file's address (+ kGameLoadBias in memory)
constexpr std::uint32_t kPlayerPos = 0x20;          // his position (vec3)
constexpr std::uint32_t kPlayerRoot = 0x178;        // his model's root scene node
constexpr std::uint32_t kNodeName = 0xc;            // char* (the node's slot 0x30, 0x73de84: ldr r0, [r0, #0xc])
constexpr std::uint32_t kNodeLink = 0x4;            // its link in its parent's children list
constexpr std::uint32_t kNodeParent = 0xd0;
constexpr std::uint32_t kNodeChildren = 0xd4;       // the children list's head (a ring through the children's links)
constexpr std::uint32_t kNodeAbsPos = 0x40;         // the absolute matrix (node+0x10) translation
constexpr std::uint32_t kNodeFlags = 0xf4;          // 0x800: its position is its bounding box's centre
constexpr char kHeadName[] = "Bip001_Head";
// his hand joints, found by the game's own init (0x2fd010) and suit change (0x2ed03c): "Bip001_R_Hand" at +0x614,
// "Bip001_L_Hand" at +0x618; the web line (0x2c313c) starts at the one its +0x300 names (0 right, 1 left)
constexpr std::uint32_t kPlayerHand[2] = {0x618, 0x614};  // the port's 0 = his left, 1 = his right

std::uint32_t g_player = 0, g_root = 0, g_head = 0;
std::uint32_t g_web[2] = {0, 0};
std::uint32_t g_web_logged[2] = {1, 1};
int g_misses = 0;          // reads with the player there and no head
long g_name_checked = -1;  // the frame the head joint's name was last checked (once a frame, not every call)
long g_last_search = -1000;
bool g_lost = false;
bool g_seen = false;

bool read_u32(std::uint32_t address, std::uint32_t& v) { return guest_read(address, &v, 4); }

bool read_vec3(std::uint32_t address, float out[3]) {
    if (!guest_read(address, out, 12)) return false;
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

bool name_is(std::uint32_t node, const char* want) {
    std::uint32_t p = 0;
    if (!read_u32(node + kNodeName, p) || p == 0) return false;
    char buf[24] = {};
    const std::size_t n = std::strlen(want) + 1;
    if (n > sizeof buf || !guest_read(p, buf, n)) return false;
    return std::memcmp(buf, want, n) == 0;
}

// The game's own walk (0x7549bc): depth first from `root` through the children's lists. Bounded: a broken list ends
// the walk, never loops.
std::uint32_t find_node(std::uint32_t root, const char* want) {
    std::uint32_t node = root;
    for (int visited = 0; visited < 8000 && node != 0; visited++) {
        if (name_is(node, want)) return node;
        // down: its first child
        std::uint32_t first = 0;
        if (read_u32(node + kNodeChildren, first) && first != 0 && first != node + kNodeChildren) {
            node = first - kNodeLink;
            continue;
        }
        // across, or up until a parent has a next child
        for (;;) {
            if (node == root) return 0;
            std::uint32_t next = 0, parent = 0;
            if (!read_u32(node + kNodeLink, next) || !read_u32(node + kNodeParent, parent) || parent == 0) return 0;
            if (next != 0 && next != parent + kNodeChildren) {
                node = next - kNodeLink;
                break;
            }
            node = parent;
        }
    }
    return 0;
}

bool position_of(std::uint32_t node, float out[3]) {
    std::uint32_t flags = 0;
    if (!read_u32(node + kNodeFlags, flags) || (flags & 0x800u) != 0) return false;
    return read_vec3(node + kNodeAbsPos, out);
}

}  // namespace

bool guest_read(std::uint32_t address, void* out, std::size_t n) {
    auto* src = guest_ptr<std::uint8_t>(address);
    if (src == nullptr || address < 0x10000) return false;
    iovec local{out, n};
    iovec remote{src, n};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(n);
}

HeadFix player_head_now(long frame) {
    HeadFix fix;
    std::uint32_t player = 0, root = 0;
    if (!read_u32(kPlayerGlobal + kGameLoadBias, player) || player == 0) return fix;  // no player (menus, loading)
    if (!read_u32(player + kPlayerRoot, root) || root == 0) return fix;
    if (!read_vec3(player + kPlayerPos, fix.player)) return fix;
    bool renamed = false;
    if (g_head != 0 && frame != g_name_checked) {
        g_name_checked = frame;
        renamed = !name_is(g_head, kHeadName);
    }
    if (player != g_player || root != g_root || renamed) {
        if (g_head != 0) LOGI("vr: the player's model changed: finding his head again");
        g_player = player;
        g_root = root;
        g_head = 0;
        g_web[0] = g_web[1] = 0;
        g_last_search = -1000;
    }
    if (g_head == 0 && frame - g_last_search >= 36) {  // at most twice a second while it is not there
        g_last_search = frame;
        g_head = find_node(root, kHeadName);
        if (g_head != 0) {
            g_seen = true;
            g_misses = 0;
            if (g_lost) LOGI("vr: his head is back: first person on again");
            g_lost = false;
            LOGI("vr: the player 0x%08x, his model 0x%08x, his head joint (%s) 0x%08x", player, root, kHeadName, g_head);
        }
    }
    if (g_head == 0 || !position_of(g_head, fix.pos) || !position_of(root, fix.root)) {
        if (++g_misses == 72 * 20 && !g_lost) {
            g_lost = true;
            LOGW("vr: the player is there but his head joint (%s) is not found under his model: first person is off",
                 kHeadName);
        }
        return fix;
    }
    // his head is within a few metres of him (a stale node would not be)
    float d = 0;
    for (int i = 0; i < 3; i++) d += (fix.pos[i] - fix.player[i]) * (fix.pos[i] - fix.player[i]);
    if (!(std::sqrt(d) < 600.0f)) {
        g_head = 0;
        return fix;
    }
    g_misses = 0;
    fix.valid = true;
    // his hand joints, as the game keeps them (they change with the suit)
    for (int h = 0; h < 2; h++) {
        std::uint32_t node = 0;
        if (!read_u32(player + kPlayerHand[h], node)) node = 0;
        g_web[h] = node;
        if (node != g_web_logged[h]) {
            g_web_logged[h] = node;
            LOGI("vr: his %s hand joint (player+0x%x) 0x%08x", h == 0 ? "left" : "right", kPlayerHand[h], node);
        }
    }
    return fix;
}

std::uint32_t player_web_node(int hand) { return hand == 0 || hand == 1 ? g_web[hand] : 0; }
std::uint32_t player_object() { return g_player; }

bool player_arm_joints(int side, ArmJoints& out) {
    if (side != 0 && side != 1) return false;
    const std::uint32_t hand = g_web[side];
    std::uint32_t fore = 0, upper = 0;
    if (hand == 0 || !read_u32(hand + kNodeParent, fore) || fore == 0 || !read_u32(fore + kNodeParent, upper) ||
        upper == 0) {
        return false;
    }
    static std::uint32_t s_logged[2] = {0, 0};
    if (s_logged[side] != hand) {
        s_logged[side] = hand;
        char names[3][24] = {};
        const std::uint32_t nodes[3] = {hand, fore, upper};
        for (int i = 0; i < 3; i++) {
            std::uint32_t p = 0;
            if (read_u32(nodes[i] + kNodeName, p) && p != 0) guest_read(p, names[i], sizeof names[i] - 1);
            names[i][sizeof names[i] - 1] = 0;
        }
        LOGI("vr: his %s arm from his skeleton: %s <- %s <- %s", side == 0 ? "left" : "right", names[0], names[1],
             names[2]);
    }
    return position_of(hand, out.wrist) && position_of(fore, out.elbow) && position_of(upper, out.shoulder);
}

namespace {

// 0.6.0: his skeleton's nodes by name, found once a model (see player.h)
struct BoneNode {
    char name[32] = {};
    std::uint32_t node = 0;
};
constexpr int kMaxBones = 128;
BoneNode g_bones[kMaxBones];
int g_bone_count = 0;
std::uint32_t g_bones_player = 0, g_bones_root = 0;
unsigned g_bones_model = 0;
long g_bones_calls = 0;
long g_bones_next_try = 0;

// The node's name, up to 31 characters (false when it cannot be read).
bool name_of(std::uint32_t node, char out[32]) {
    std::uint32_t p = 0;
    std::memset(out, 0, 32);
    if (!read_u32(node + kNodeName, p) || p == 0) return false;
    // a name may end near the end of a mapping: read less until it reads
    for (std::size_t n = 31; n >= 8; n -= 8) {
        if (guest_read(p, out, n)) {
            out[31] = 0;
            return true;
        }
    }
    return false;
}

// Every node under `root` whose name starts "Bip001" (the same bounded depth-first walk as find_node).
int collect_bones(std::uint32_t root) {
    int count = 0;
    std::uint32_t node = root;
    for (int visited = 0; visited < 8000 && node != 0; visited++) {
        char nm[32];
        if (name_of(node, nm) && std::strncmp(nm, "Bip001", 6) == 0 && count < kMaxBones) {
            std::memcpy(g_bones[count].name, nm, 32);
            g_bones[count].node = node;
            count++;
        }
        std::uint32_t first = 0;
        if (read_u32(node + kNodeChildren, first) && first != 0 && first != node + kNodeChildren) {
            node = first - kNodeLink;
            continue;
        }
        for (;;) {
            if (node == root) return count;
            std::uint32_t next = 0, parent = 0;
            if (!read_u32(node + kNodeLink, next) || !read_u32(node + kNodeParent, parent) || parent == 0) return count;
            if (next != 0 && next != parent + kNodeChildren) {
                node = next - kNodeLink;
                break;
            }
            node = parent;
        }
    }
    return count;
}

}  // namespace

int player_joint_matrices(const char* const* names, int n, float (*out)[16], bool* ok, unsigned* model) {
    for (int i = 0; i < n; i++) ok[i] = false;
    std::uint32_t player = 0, root = 0;
    if (!read_u32(kPlayerGlobal + kGameLoadBias, player) || player == 0) return 0;
    if (!read_u32(player + kPlayerRoot, root) || root == 0) return 0;
    g_bones_calls++;
    bool stale = player != g_bones_player || root != g_bones_root || g_bone_count == 0;
    // now and then: the first kept node still has its name (a model freed and its memory reused would not)
    if (!stale && g_bones_calls % 64 == 0) {
        char nm[32];
        stale = !name_of(g_bones[0].node, nm) || std::strcmp(nm, g_bones[0].name) != 0;
    }
    if (stale) {
        if (g_bones_calls < g_bones_next_try && player == g_bones_player && root == g_bones_root) return 0;
        g_bones_player = player;
        g_bones_root = root;
        g_bone_count = collect_bones(root);
        g_bones_model++;
        g_bones_next_try = g_bones_calls + 36;  // not found: try again a little later, not every call
        LOGI("vr: his skeleton: %d Bip001 joints under his model 0x%08x (player 0x%08x)", g_bone_count, root, player);
        if (g_bone_count == 0) return 0;
    }
    if (model != nullptr) *model = g_bones_model;
    int read = 0;
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < g_bone_count; k++) {
            if (std::strcmp(g_bones[k].name, names[i]) != 0) continue;
            float m[16];
            if (guest_read(g_bones[k].node + 0x10, m, sizeof m)) {
                bool fine = true;
                for (float v : m) fine = fine && std::isfinite(v);
                if (fine) {
                    std::memcpy(out[i], m, sizeof m);
                    ok[i] = true;
                    read++;
                }
            }
            break;
        }
    }
    return read;
}

bool player_head_lost() { return g_lost; }

bool player_head_seen() { return g_seen; }

// 0.6.1: his state machine is [player+0x160] (every user loads it so: 0x27ffbc, 0x308a84, 0x2f4048 ...). 0x44c8b8 gives
// its state's type, down to the innermost machine (a state may hold one: MCCombat): `do { st = [sm+0x18]; if (!st)
// return -1; sm = [st+8]; } while (sm); return [[st+4]+4];`. The same walk here, read-only and bounded.
int player_move_type() {
    constexpr std::uint32_t kPlayerMachine = 0x160, kMachineState = 0x18, kStateInner = 8, kStateDef = 4, kDefType = 4;
    std::uint32_t player = 0, sm = 0;
    if (!read_u32(kPlayerGlobal + kGameLoadBias, player) || player == 0) return -1;
    if (!read_u32(player + kPlayerMachine, sm) || sm == 0) return -1;
    for (int depth = 0; depth < 8; depth++) {
        std::uint32_t st = 0, inner = 0, def = 0, type = 0;
        if (!read_u32(sm + kMachineState, st) || st == 0 || !read_u32(st + kStateInner, inner)) return -1;
        if (inner != 0) {
            sm = inner;
            continue;
        }
        if (!read_u32(st + kStateDef, def) || def == 0 || !read_u32(def + kDefType, type)) return -1;
        return type < 256 ? static_cast<int>(type) : -1;  // the graphs' types are all under 64
    }
    return -1;
}

namespace {
MoveTracker g_move;
}  // namespace

Move player_move() { return g_move.now_; }
bool player_move_from_game() { return g_move.from_game; }
Move player_move_step(Move guess, double now) { return g_move.step(player_move_type(), guess, now); }

bool player_position(float out[3]) {
    std::uint32_t player = 0;
    return read_u32(kPlayerGlobal + kGameLoadBias, player) && player != 0 && read_vec3(player + kPlayerPos, out);
}

bool player_model_up(float out[3]) {
    constexpr std::uint32_t kNodeAbsZ = 0x30;  // the absolute matrix (node+0x10), its third column
    std::uint32_t player = 0, root = 0;
    if (!read_u32(kPlayerGlobal + kGameLoadBias, player) || player == 0) return false;
    if (!read_u32(player + kPlayerRoot, root) || root == 0 || !read_vec3(root + kNodeAbsZ, out)) return false;
    const float len = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
    if (!(len > 0.01f && len < 100.0f)) return false;
    for (int i = 0; i < 3; i++) out[i] /= len;
    return true;
}

}  // namespace tvr
