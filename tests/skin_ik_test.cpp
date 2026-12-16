// SPDX-License-Identifier: GPL-3.0-or-later
// gl/skin_ik.cpp (0.6.0, the whole body on the skeleton's table) on the PC, against the real table: the game's pose
// built from the table's own bind (and random animation), placed anywhere in the world; then the arms, the turn, the
// lean and crouch, the legs, the eases, the head, the limbs and the checks. Built by tools/test_ik.py (the .cpp is
// included: its solver lives in an unnamed namespace).
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>

#include "gl/skin_ik.cpp"
#include "overlay_hand.inc"  // vr/overlay.cpp's hand, taken by tools/test_ik.py

namespace {
std::string g_last_log;
}

namespace tvr {
void logf(int, const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    g_last_log = buf;
    std::printf("      log: %s\n", buf);
}
}  // namespace tvr

namespace {
using namespace tvr::glx::skin;

// the engine's nodes for check_palette: the test's world frames as 4x4 (column-major), or none
bool g_nodes_on = false;
float g_nodes[84][16];
unsigned g_nodes_model = 1;
}  // namespace

namespace tvr {
int player_joint_matrices(const char* const* names, int n, float (*out)[16], bool* ok, unsigned* model) {
    int read = 0;
    for (int i = 0; i < n; i++) {
        ok[i] = false;
        if (!g_nodes_on) continue;
        const int j = joint(names[i]);
        if (j < 0) continue;
        std::memcpy(out[i], g_nodes[j], 64);
        ok[i] = true;
        read++;
    }
    if (model != nullptr) *model = g_nodes_model;
    return read;
}
}  // namespace tvr

namespace {

int g_fail = 0;
void check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) g_fail++;
}

constexpr float kDt = 1.0f / 72.0f;
double g_now = 100.0;
long g_fr = 1000;

// ---- the game's pose: the table's bind with extra local turns, the whole model turned `yaw` about Z, scaled, moved
struct Pose {
    M3 extra[kJoints_n];
    float yaw = 0;
    float sc = 1;
    V at{1000, -2000, 50};
};
Fr g_w[kJoints_n];  // the game's world frames (rigid part; positions include the scale)
float g_tbones[kMaxPalette * 16];
float g_tout[kMaxPalette * 16];

void build(const Pose& p) {
    const Rig& r = g_rig;
    Fr a[kJoints_n];
    for (int j = 0; j < kJoints_n; j++) {
        Fr l = r.local[j];
        l.r = mul(l.r, p.extra[j]);
        a[j] = r.parent[j] >= 0 ? fmul(a[r.parent[j]], l) : Fr{mul(r.bind[j].r, p.extra[j]), r.bind[j].p};
    }
    const M3 place = axis_angle(V{0, 0, 1}, p.yaw);
    for (int j = 0; j < kJoints_n; j++) {
        g_w[j].r = mul(place, a[j].r);
        g_w[j].p = mul(place, a[j].p) * p.sc + p.at;
        // the node's matrix (with the scale)
        float* n = g_nodes[j];
        for (int c = 0; c < 3; c++) {
            const V v = col(g_w[j].r, c) * p.sc;
            n[c * 4] = v.x, n[c * 4 + 1] = v.y, n[c * 4 + 2] = v.z, n[c * 4 + 3] = 0;
        }
        n[12] = g_w[j].p.x, n[13] = g_w[j].p.y, n[14] = g_w[j].p.z, n[15] = 1;
    }
    // palette[s] = node * inverse_bind (as the engine would upload it)
    std::memset(g_tbones, 0, sizeof g_tbones);
    for (int s = 0; s < kSlots_n; s++) {
        const float* N = g_nodes[r.joint_of_slot[s]];
        const float* IB = kInverseBind[s];
        float* P = g_tbones + s * 16;
        for (int c = 0; c < 4; c++) {
            for (int i = 0; i < 3; i++) {
                float v = 0;
                for (int k = 0; k < 3; k++) v += N[k * 4 + i] * IB[c * 3 + k];
                if (c == 3) v += N[12 + i];
                P[c * 4 + i] = v;
            }
            P[c * 4 + 3] = c == 3 ? 1.0f : 0.0f;
        }
    }
}

Targets base_targets(V view) {
    Targets t;
    t.on = true;
    put(g_w[g_rig.head].p, t.head);
    t.up[2] = 1;
    put(unit(view), t.forward);
    put(cross(unit(view), V{0, 0, 1}), t.right);
    t.scale = 100;
    t.hide_head = true;
    t.body_state = 0;
    t.lean_valid = true;
    return t;
}

// one frame: the targets, the draw; the posed frames read back from the new palette
Fr g_f[kJoints_n];
float g_fsc = 1;
bool frame(const Targets& t, int count = kSlots_n) {
    g_now += kDt;
    g_clock_override = g_now;
    begin_frame(++g_fr);
    set_targets(t);
    const bool r = pose(MeshKey{}, g_tbones, count, nullptr, nullptr, nullptr, g_tout);
    game_frames(r ? g_tout : g_tbones, g_f, g_fsc);
    return r;
}

bool all_finite(const float* m, int n) {
    for (int i = 0; i < n; i++) {
        if (!std::isfinite(m[i])) return false;
    }
    return true;
}

float rot_err(const M3& a, const M3& b) { return angle_of(mul(a, tr(b))); }

V hand_fingers_world(int side, const M3& r) { return mul(r, g_rig.side[side].f_l); }
V hand_back_world(int side, const M3& r) { return mul(r, g_rig.side[side].b_l); }

// a hand target: the game's hand moved by `d`, turned by `turn`, curled `c`
Hand hand_at(int side, V wrist, const M3& turn, float c) {
    Hand h;
    h.valid = true;
    put(wrist, h.wrist);
    put(mul(turn, hand_fingers_world(side, g_w[g_rig.side[side].hand].r)), h.fingers);
    put(mul(turn, hand_back_world(side, g_w[g_rig.side[side].hand].r)), h.back);
    for (float& x : h.curl) x = c;
    return h;
}

void fresh() {
    reset();
    g_fr += 100;  // a gap: everything from the game's again
}

// Jumps in a run: a joint's step in a frame over twice the larger of the steps either side of it, plus 2 units (an
// eased motion never does that; a pose flipping round in a frame does). The head left out (hidden). `worst` and
// `where`: the largest step against its neighbours' seen.
int count_spikes(const float (*steps)[kJoints_n], int frames, int trial, float& worst, char* where) {
    int n = 0;
    for (int i = 1; i < frames; i++) {
        for (int j = 0; j < kJoints_n; j++) {
            if (g_rig.slot[j] < 0 || j == g_rig.head) continue;
            const float a = i > 1 ? steps[i - 1][j] : 0.0f;
            const float b = i + 1 < frames ? steps[i + 1][j] : 0.0f;
            const float nb = std::max(a, b), st = steps[i][j];
            const float ratio = st / (nb + 1.0f);
            if (ratio > worst) {
                worst = ratio;
                std::snprintf(where, 96, " at run %d frame %d, %s: %.2f against %.2f", trial, i, kJoints[j].name, st, nb);
            }
            if (st > 2.0f * nb + 2.0f) n++;
        }
    }
    return n;
}

// The bones' lengths: the legs his own; an arm his own or longer by the stretch (0.6.1: at most kStretchMost as a whole,
// the upper arm and the forearm in their parts of it), never shorter.
float lengths_err(const Fr* f, float sc) {
    float e = 0;
    for (const Side& s : g_rig.side) {
        const float u = len(f[s.ft].p - f[s.upper].p) / sc, w = len(f[s.hand].p - f[s.ft].p) / sc;
        const float k = (u + w) / (s.l_upper + s.l_fore);
        e = std::max({e, (1.0f - k) * 44.0f, (k - kStretchMost) * 44.0f});
        e = std::max(e, std::fabs(u - s.l_upper * (1 + (k - 1) * kUpperShare)));
        e = std::max(e, std::fabs(len(f[s.calf].p - f[s.thigh].p) - s.l_thigh * sc));
        e = std::max(e, std::fabs(len(f[s.foot].p - f[s.calf].p) - s.l_calf * sc));
    }
    return e;
}

}  // namespace

int main() {
    // ---- the table
    check(build_rig() && g_rig.ok, "the table holds together (parents first, every named joint there)");
    {
        float worst = 0;
        for (int s = 0; s < kSlots_n; s++) {
            const int j = g_rig.joint_of_slot[s];
            const Fr& b = g_rig.bind[j];
            const float* IB = kInverseBind[s];
            for (int c = 0; c < 4; c++) {
                for (int i = 0; i < 3; i++) {
                    float v = 0;
                    for (int k = 0; k < 3; k++) v += b.r.m[i][k] * IB[c * 3 + k];
                    if (c == 3) v += (i == 0 ? b.p.x : i == 1 ? b.p.y : b.p.z);
                    const float want = c == i ? 1.0f : 0.0f;
                    worst = std::max(worst, std::fabs(v - want) * (c == 3 ? 0.01f : 1.0f));
                }
            }
        }
        std::printf("      bind * inverse bind: worst %.2g (from the identity)\n", worst);
        check(worst < 1e-3f, "bind(joint) * inverse_bind(slot) is the identity for all 54 slots");
        const Side& L = g_rig.side[0];
        check(std::fabs(L.l_upper - 20.80f) < 0.02f && std::fabs(L.l_fore - 23.28f) < 0.02f &&
                  std::fabs(L.l_thigh - 42.30f) < 0.02f && std::fabs(L.l_calf - 45.14f) < 0.02f,
              "the bone lengths are the skeleton report's (20.80, 23.28, 42.30, 45.14)");
        bool signs = true;
        for (int k = 0; k < 2; k++) {
            for (int f = 1; f < 5; f++) signs = signs && g_rig.side[k].fsign[f] > 0;
        }
        check(signs, "the fingers curl about their own +Z (the report: fingers curl positive)");
        // the back of his hand: the hand joint's -Y; the first and middle fingers' hinges lie in the palm's plane
        bool palm = true;
        for (int k = 0; k < 2; k++) {
            const Side& s = g_rig.side[k];
            const M3 hb = g_rig.bind[s.hand].r;
            const V back = mul(hb, s.b_l);
            palm = palm && dot(back, -col(hb, 1)) > 0.99f;
            for (int f = 1; f <= 2; f++) palm = palm && std::fabs(dot(col(g_rig.bind[s.finger[f][0]].r, 2), back)) < 0.3f;
        }
        check(palm, "the back of his hand is his hand joint's -Y; the first two fingers' hinges lie in the palm's plane");
    }

    Pose p0;
    p0.yaw = 0.3f;
    build(p0);
    const V face0 = mul(axis_angle(V{0, 0, 1}, p0.yaw), V{0, -1, 0});

    // ---- his palette known; others not
    {
        fresh();
        Targets t = base_targets(face0);
        check(frame(t), "his palette is taken as his");
        Targets far = t;
        far.head[0] += 500;
        fresh();
        check(!frame(far), "a palette whose head slot is 5 m from his head node is not his");
        Pose big = p0;
        big.sc = 1.0f;
        build(big);
        // stretch his forearm: another character's proportions
        float saved[16];
        std::memcpy(saved, g_tbones + 21 * 16, 64);
        g_tbones[21 * 16 + 12] += 8.0f;
        fresh();
        check(!frame(base_targets(face0)), "a palette with other bone lengths is not his");
        std::memcpy(g_tbones + 21 * 16, saved, 64);
        Targets off = t;
        off.on = false;
        fresh();
        check(!frame(off), "nothing is posed with the targets off (third person)");
        check(!frame(t, 20), "a palette of 20 bones is not taken as his body");
    }

    // ---- at rest (standing, looking where he faces, no hands, no lean): the game's pose, the head hidden
    {
        fresh();
        build(p0);
        Targets t = base_targets(face0);
        for (int i = 0; i < 40; i++) frame(t);
        float ep = 0, er = 0;
        for (int j = 0; j < kJoints_n; j++) {
            if (g_rig.slot[j] < 0 || j == g_rig.head) continue;
            ep = std::max(ep, len(g_f[j].p - g_w[j].p));
            er = std::max(er, rot_err(g_f[j].r, g_w[j].r));
        }
        std::printf("      at rest: worst joint %.4f units, %.5f rad from the game's\n", ep, er);
        check(ep < 0.05f && er < 2e-3f, "at rest his body is the game's (to 0.05 units)");
        const float* hb = g_tout + g_rig.slot[g_rig.head] * 16;
        bool zero = true;
        for (int i = 0; i < 12; i++) zero = zero && hb[i] == 0.0f;
        check(zero && status().head_hidden && len(vec(hb + 12) - g_w[g_rig.head].p) < 0.05f,
              "his head slot is pulled to the top of his neck (not drawn), status says so");
        check(status().state == kFollowing, "status: following");
        // the read-only check against the nodes
        g_nodes_on = true;
        g_nodes_model++;
        g_check_next = 0;
        frame(t);
        check(g_last_log.find("54 of 54 slots match") != std::string::npos,
              "the palette checked against his nodes (node+0x10 * inverse bind): 54 of 54 match, logged");
        g_nodes_on = false;
    }

    // ---- the arms: a reachable target, its orientation, the twist bones, the lengths
    {
        fresh();
        Pose p = p0;
        build(p);
        for (int side = 0; side < 2; side++) {
            fresh();
            const Side& s = g_rig.side[side];
            const V sh = g_w[s.upper].p;
            const V left = cross(V{0, 0, 1}, face0);
            const V out = side == 0 ? left : -left;
            const V want = sh + face0 * 25.0f + out * 8.0f - V{0, 0, 22};
            const M3 turn = axis_angle(unit(face0), 0.6f);
            Targets t = base_targets(face0);
            t.hand[side] = hand_at(side, want, turn, 0);
            for (int i = 0; i < 40; i++) frame(t);
            const V f = unit(vec(t.hand[side].fingers)), b = unit(vec(t.hand[side].back));
            const float dw = len(g_f[s.hand].p - want);
            const float of = dot(hand_fingers_world(side, g_f[s.hand].r), f);
            const float ob = dot(hand_back_world(side, g_f[s.hand].r), b);
            std::printf("      %s arm: wrist %.3f units off, fingers %.5f, back %.5f\n", side == 0 ? "his left" : "his right",
                        dw, of, ob);
            check(dw < 0.2f, side == 0 ? "his left wrist reaches the player's" : "his right wrist reaches the player's");
            check(of > 0.999f && ob > 0.999f, "the hand is turned as the controller");
            check(lengths_err(g_f, 1) < 0.05f, "upper arm and forearm as long as the player's, in their parts");
            const V E = g_f[s.ft].p, W = g_f[s.hand].p;
            const V ft1 = g_f[s.ft1].p;
            const float off_line = len(perp(ft1 - E, unit(W - E)));
            const float along = dot(ft1 - E, unit(W - E)) / len(W - E);
            check(off_line < 0.2f && std::fabs(along - 0.5f) < 0.02f, "ForeTwist1 half way along the forearm, on it");
            const V mid = (sh + W) * 0.5f;
            check(dot(E - mid, V{0, 0, 1}) < 0, "the elbow is below the shoulder-wrist line");
            check(status().posed[side] && !status().posed[1 - side], "status: that arm (only) posed");
            // the twist bones share the hand's turn about the forearm: ForeTwist1's X still along the forearm
            check(dot(col(g_f[s.ft1].r, 0), unit(W - E)) > 0.999f && dot(col(g_f[s.ft].r, 0), unit(W - E)) > 0.999f,
                  "ForeTwist and ForeTwist1 lie along the forearm");
        }
        // too far: on the line, at full reach, finite
        fresh();
        Targets t = base_targets(face0);
        const Side& s = g_rig.side[1];
        const V want = g_w[s.upper].p + face0 * 200.0f;
        t.hand[1] = hand_at(1, want, M3{}, 0);
        for (int i = 0; i < 40; i++) frame(t);
        const V sh = g_f[s.upper].p, W = g_f[s.hand].p;
        const float on = dot(unit(W - sh), unit(want - sh));
        const float most_reach = kStretchMost * (s.l_upper + s.l_fore);
        check(all_finite(g_tout, kSlots_n * 16) && on > 0.995f && len(W - sh) > (kStraight - 0.002f) * most_reach &&
                  len(W - sh) < (kStraight + 0.002f) * most_reach,
              "a hand out of reach: the arm toward it at its longest, kStraight of its reach (the elbow not locked), no NaN");
        check(len(g_f[s.clav].p - g_w[s.clav].p) < 0.01f && rot_err(g_f[s.clav].r, g_w[s.clav].r) > 0.05f,
              "a far hand turns the clavicle toward it");
    }

    // ---- the ease: in and out without jumps
    {
        fresh();
        build(p0);
        Targets t = base_targets(face0);
        const Side& s = g_rig.side[0];
        const V want = g_w[s.upper].p + face0 * 25.0f + cross(V{0, 0, 1}, face0) * 8.0f - V{0, 0, 22};
        const float dist = len(want - g_w[s.hand].p);
        float most = 0;
        V last = g_w[s.hand].p;
        for (int i = 0; i < 10; i++) frame(t);
        t.hand[0] = hand_at(0, want, M3{}, 0.5f);
        int i_reach = -1;
        for (int i = 0; i < 40; i++) {
            frame(t);
            const V now = g_f[s.hand].p;
            most = std::max(most, len(now - last));
            last = now;
            if (i_reach < 0 && len(now - want) < 0.3f) i_reach = i;
        }
        const float bound = dist * 1.5f * kDt / 0.15f * 1.25f + 0.5f;
        std::printf("      ease in: the most in a frame %.2f units (bound %.2f), reached after %d frames\n", most, bound,
                    i_reach + 1);
        check(most < bound, "the arm eases in with no jump");
        check(i_reach >= 0 && i_reach < 14, "and is there within 0.2 s");
        t.hand[0].valid = false;
        most = 0;
        for (int i = 0; i < 30; i++) {
            frame(t);
            const V now = g_f[s.hand].p;
            most = std::max(most, len(now - last));
            last = now;
        }
        check(most < bound, "a lost hand eases out with no jump");
        check(len(g_f[s.hand].p - g_w[s.hand].p) < 0.05f && !status().posed[0], "and the arm is the game's again");
    }

    // ---- the whole body's turn
    {
        const V view = mul(axis_angle(V{0, 0, 1}, 1.4f), face0);  // 80 degrees to his left
        for (int state = 0; state < 5; state++) {
            fresh();
            build(p0);
            Targets t = base_targets(view);
            t.body_state = state;
            float most = 0;
            Fr prev[kJoints_n];
            frame(t);
            for (int j = 0; j < kJoints_n; j++) prev[j] = g_f[j];
            for (int i = 0; i < 60; i++) {
                frame(t);
                for (int j = 0; j < kJoints_n; j++) {
                    if (g_rig.slot[j] < 0 || j == g_rig.head) continue;
                    most = std::max(most, len(g_f[j].p - prev[j].p));
                    prev[j] = g_f[j];
                }
            }
            const V up{0, 0, 1};
            const V fp = facing(g_f[g_rig.pelvis], g_rig.face_pelvis, up);
            const V fc = facing(g_f[g_rig.spine2], g_rig.face_spine2, up);
            const float ap = angle_about(face0, fp, up) / kDeg, ac = angle_about(face0, fc, up) / kDeg;
            const float head = len(g_f[g_rig.neck].p - g_w[g_rig.neck].p);
            std::printf("      state %d: pelvis turned %.1f deg, chest %.1f deg, the neck %.2f units off, the most a joint"
                        " moved in a frame %.2f units\n", state, ap, ac, head, most);
            const bool whole = state == 0 || state == 2 || state == 4;  // the whole body turns (all, or 0.6 of it)
            check(most < (whole ? 14.0f : 9.0f), "the turn eases with no jump (an 80 degree turn in about 0.15 s: no joint more than 14 units in a frame)");
            check(lengths_err(g_f, 1) < 0.05f, "limb lengths kept through the turn");
            if (state == 0) {
                check(std::fabs(ap - 80) < 2 && std::fabs(ac - 80) < 2, "standing: the whole body faces the view");
                check(len(perp(g_f[g_rig.head].p - g_w[g_rig.head].p, up)) < 0.5f, "standing: turned about his head");
                const Side& L = g_rig.side[0];
                const V turned = g_w[g_rig.head].p + mul(axis_angle(up, 80 * kDeg), g_w[L.foot].p - g_w[g_rig.head].p);
                check(len(g_f[L.foot].p - turned) < 0.5f, "standing: the feet turned with him, planted");
            } else if (state == 1) {
                check(std::fabs(ap) < 1, "running: the pelvis and legs the game's");
                check(std::fabs(ac - 50) < 3, "running: the chest twisted the last 50 degrees toward the view");
                const Side& L = g_rig.side[0];
                check(len(g_f[L.foot].p - g_w[L.foot].p) < 0.1f, "running: the feet the game's");
            } else if (state == 3) {
                // upright on a wall (climbing it): his own long axis is the world's up, so the twist about it is the
                // running one's, 50 degrees at most; the pelvis and legs the game's
                check(std::fabs(ap) < 1 && std::fabs(ac - 50) < 3,
                      "on a wall: the pelvis the game's, the chest twisted 50 degrees at most about his own long axis");
            } else {
                // in the air or a swing: 0.6 of the turn (70 degrees at most) as the whole body, the spine the rest
                check(std::fabs(ap - 48) < 2 && std::fabs(ac - 80) < 2,
                      state == 2 ? "in the air: the whole body 0.6 of the turn (48 deg), the chest all of it"
                                 : "swinging: the whole body 0.6 of the turn (48 deg), the chest all of it");
            }
        }
    }

    // ---- crouch and lean, the feet planted; the legs blended off when he runs or leaves the ground
    {
        fresh();
        build(p0);
        Targets t = base_targets(face0);
        put(V{0, 0, -30}, t.lean);
        for (int i = 0; i < 60; i++) frame(t);
        const V up{0, 0, 1};
        (void)up;
        const float head = len(g_f[g_rig.head].p - (g_w[g_rig.head].p + V{0, 0, -30}));
        float feet = 0;
        for (const Side& s : g_rig.side) feet = std::max(feet, len(g_f[s.foot].p - g_w[s.foot].p));
        std::printf("      crouch 30: his head %.2f units from the target, feet %.3f from the game's\n", head, feet);
        check(head < 2.0f, "a crouch lowers him to the player's head");
        check(feet < 0.3f, "standing: the feet stay planted");
        check(lengths_err(g_f, 1) < 0.05f, "the legs keep their lengths in the crouch");
        bool fwd = true;
        for (const Side& s : g_rig.side) {
            const V mid = (g_f[s.thigh].p + g_f[s.foot].p) * 0.5f;
            fwd = fwd && dot(g_f[s.calf].p - mid, face0) > 2.0f;
        }
        check(fwd, "the knees bend forward");
        check(g_f[g_rig.pelvis].p.z < g_w[g_rig.pelvis].p.z - 25, "the pelvis lowered");
        // a lean forward as a player leans: the head 25 cm on and down on a 60 cm arc about the hips (5.5 cm). (Session
        // 16's first test asked for 25 on at the same height: his legs are straight in this pose (the table's bind),
        // so his hips cannot rise and no body reaches that; it is checked below as the unreachable case.)
        Targets lean = t;
        const V arc = face0 * 25.0f - V{0, 0, 60.0f - std::sqrt(60.0f * 60.0f - 25.0f * 25.0f)};
        put(arc, lean.lean);
        for (int i = 0; i < 60; i++) frame(lean);
        const float hl = len(g_f[g_rig.head].p - (g_w[g_rig.head].p + arc));
        std::printf("      lean 25 forward (5.5 down): his head %.2f units from the target (status %.2f)\n", hl,
                    status().head_off);
        check(hl < 1.0f && std::fabs(status().head_off - hl) < 0.01f, "a lean bends him to the player's head (status says how near)");
        float feet2 = 0;
        for (const Side& s : g_rig.side) feet2 = std::max(feet2, len(g_f[s.foot].p - g_w[s.foot].p));
        check(feet2 < 0.3f && lengths_err(g_f, 1) < 0.05f, "the feet stay planted in the lean, the legs their lengths");
        bool lean_fwd = dot(g_f[g_rig.neck].p - g_f[g_rig.pelvis].p, face0) > 10.0f;
        check(lean_fwd, "the lean bends his spine forward");
        // the same 25 on with no drop: out of reach with straight legs; as near as the legs let him, the feet planted
        Targets level = t;
        put(face0 * 25.0f, level.lean);
        for (int i = 0; i < 60; i++) frame(level);
        const V miss = (g_w[g_rig.head].p + face0 * 25.0f) - g_f[g_rig.head].p;
        float feet3 = 0;
        for (const Side& s : g_rig.side) feet3 = std::max(feet3, len(g_f[s.foot].p - g_w[s.foot].p));
        std::printf("      lean 25 forward level (out of reach): his head %.2f units off (%.2f of it up), feet %.3f\n",
                    len(miss), dot(miss, V{0, 0, 1}), feet3);
        check(len(miss) < 4.0f && dot(miss, V{0, 0, 1}) > 0 && feet3 < 0.3f && all_finite(g_tout, kSlots_n * 16),
              "a lean out of reach: as near as the legs allow (short of it upward), the feet planted, finite");
        // the lean eased: a recentre zeroing a 30 cm crouch at once does not jump him
        {
            Targets c30 = t;
            put(V{0, 0, -30}, c30.lean);
            for (int i = 0; i < 60; i++) frame(c30);
            Targets zero = t;
            put(V{0, 0, 0}, zero.lean);
            float most = 0;
            Fr prev[kJoints_n];
            for (int j = 0; j < kJoints_n; j++) prev[j] = g_f[j];
            int settled = -1;
            for (int i = 0; i < 40; i++) {
                frame(zero);
                for (int j = 0; j < kJoints_n; j++) {
                    if (g_rig.slot[j] < 0 || j == g_rig.head) continue;
                    most = std::max(most, len(g_f[j].p - prev[j].p));
                    prev[j] = g_f[j];
                }
                if (settled < 0 && len(g_f[g_rig.head].p - g_w[g_rig.head].p) < 0.5f) settled = i;
            }
            std::printf("      a 30 cm crouch zeroed at once: the most a joint moved in a frame %.2f, back in %d frames\n",
                        most, settled + 1);
            // a critically damped spring at 25/s moves at most x0 * 25 / e a second: 30 * 25 / 2.718 / 72 = 3.8 a frame
            check(most < 4.5f && settled >= 0 && settled < 20, "a lean zeroed at once eases him back (no jump, about 0.2 s)");
        }
        // a lean moving as a player's neck does (up to 0.9 m/s): his head on it every frame, not trailing (the view is
        // put on his head joint + lean at once: a trailing head would show his neck behind the view)
        {
            Targets mv = t;
            float off = 0;
            for (int i = 0; i < 150; i++) {
                const float tt = i * kDt;
                const V l = face0 * (12.0f * std::sin(tt * 4.0f)) + V{0, 0, -8.0f + 8.0f * std::cos(tt * 5.0f)};
                put(l, mv.lean);
                frame(mv);
                if (i >= 40) off = std::max(off, len(g_f[g_rig.head].p - (g_w[g_rig.head].p + l)));
            }
            std::printf("      a lean moving at up to 0.9 m/s: his head at most %.2f units off it\n", off);
            check(off < 0.6f, "a moving lean: his head on it every frame (not trailing the view)");
        }
        // now in the air, still crouched: the legs the game's (carried by the pelvis, which is the game's again)
        for (int i = 0; i < 60; i++) frame(t);
        for (int to = 1; to <= 2; to++) {
            Targets a = t;
            a.body_state = to;
            float most = 0;
            V last = g_f[g_rig.side[0].foot].p;
            for (int i = 0; i < 40; i++) {
                frame(a);
                most = std::max(most, len(g_f[g_rig.side[0].foot].p - last));
                last = g_f[g_rig.side[0].foot].p;
            }
            float legs = 0;
            for (const Side& s : g_rig.side) {
                legs = std::max(legs, len((g_f[s.foot].p - g_f[s.thigh].p) - (g_w[s.foot].p - g_w[s.thigh].p)));
                legs = std::max(legs, rot_err(mul(tr(g_f[s.thigh].r), g_f[s.calf].r), mul(tr(g_w[s.thigh].r), g_w[s.calf].r)));
            }
            std::printf("      to state %d: the foot moved at most %.2f units a frame; the legs %.3f from the game's\n", to,
                        most, legs);
            check(most < 6.0f, to == 1 ? "standing -> running: the legs blend off with no jump"
                                       : "standing -> in the air: the legs blend off with no jump");
            if (to == 1) {
                // 0.6.1: running, the feet are the game's and his legs bend with the crouch (the pelvis lowered)
                const float feet = std::max(len(g_f[g_rig.side[0].foot].p - g_w[g_rig.side[0].foot].p),
                                            len(g_f[g_rig.side[1].foot].p - g_w[g_rig.side[1].foot].p));
                const float down = dot(g_w[g_rig.pelvis].p - g_f[g_rig.pelvis].p, V{0, 0, 1});
                std::printf("      running crouched: the feet %.2f units from the game's, the pelvis %.1f units down\n", feet,
                            down);
                check(feet < 0.1f && down > 10.0f, "and then running: the feet the game's, the legs bent by the crouch");
            } else {
                // 0.6.1: in the air nothing holds his feet: the whole of him moved by the lean, his legs the game's
                const float off = len(g_f[g_rig.pelvis].p - (g_w[g_rig.pelvis].p + V{0, 0, -30}));
                std::printf("      in the air crouched: the pelvis %.2f units from the game's moved by the lean\n", off);
                check(legs < 0.05f && off < 0.5f, "and then in the air: the legs the game's, the whole of him moved by the lean");
            }
            for (int i = 0; i < 60; i++) frame(t);  // back to standing
        }
    }

    // ---- the fingers
    {
        fresh();
        build(p0);
        Targets t = base_targets(face0);
        const Side& s = g_rig.side[1];
        const V want = g_w[s.upper].p + face0 * 25.0f - V{0, 0, 20};
        // each finger's knuckle, joints and tip (the Nub carried with the end joint) at curl c, in his hand's frame:
        // x along the fingers, y out of the back, z = x * y (the hand's frame as the controller gives it)
        const auto finger_at = [&](float c, V out[5][4]) {
            t.hand[1] = hand_at(1, want, M3{}, c);
            for (int i = 0; i < 30; i++) frame(t);
            const M3 hr = g_f[s.hand].r;
            const V fx = hand_fingers_world(1, hr), by = hand_back_world(1, hr), sz = cross(fx, by);
            for (int f = 0; f < 5; f++) {
                for (int i = 0; i < 4; i++) {
                    // the Nub (the tip) follows the end joint in the table: game_frames places it from its parent
                    const V d = g_f[i < 3 ? s.finger[f][i] : s.finger[f][2] + 1].p - g_f[s.hand].p;
                    out[f][i] = V{dot(d, fx), dot(d, by), dot(d, sz)};
                }
            }
        };
        V open[5][4], fist[5][4], half[5][4], bent[5][4], wild[5][4];
        finger_at(0, open);
        finger_at(1, fist);
        finger_at(0.5f, half);
        finger_at(kCurlLeast, bent);
        finger_at(7.0f, wild);  // past a fist: drawn as a fist
        bool nub_ok = true;
        for (int f = 0; f < 5; f++) nub_ok = nub_ok && std::strstr(kJoints[s.finger[f][2] + 1].name, "Nub") != nullptr;
        check(nub_ok, "(the test's own check: each finger's Nub follows its end joint in the table)");
        bool flat = true, fist_ok = true, mono = true, back_ok = true;
        float seg = 0;
        for (int f = 1; f < 5; f++) {
            // open: straight and in the palm's plane (each bone square to the back of the hand)
            for (int i = 0; i < 3; i++) {
                const V d = unit(open[f][i + 1] - open[f][i]);
                flat = flat && std::fabs(d.y) < 0.02f && dot(d, unit(open[f][1] - open[f][0])) > 0.999f;
            }
            // a fist: the tip on the palm's side of the knuckle, back behind it toward the wrist, near the palm
            const V k = fist[f][0], tip = fist[f][3];
            const float total = len(open[f][3] - open[f][0]);
            fist_ok = fist_ok && tip.y < k.y - 0.5f && tip.y < -1.0f && tip.x < k.x - 1.0f && len(tip - k) < 0.5f * total;
            // on the way: the knuckle's bone turns toward the palm (its back component falls) all the way
            const float b0 = unit(open[f][1] - open[f][0]).y, b5 = unit(half[f][1] - half[f][0]).y,
                        b1 = unit(fist[f][1] - fist[f][0]).y;
            mono = mono && b0 > b5 + 0.2f && b5 > b1 + 0.2f;
            // bent back: the tip on the back's side of the straight finger
            back_ok = back_ok && bent[f][3].y > open[f][3].y + 0.5f;
            std::printf("      finger %d: open tip (%.2f %.2f %.2f), fist tip (%.2f %.2f %.2f), knuckle (%.2f %.2f %.2f)\n", f,
                        open[f][3].x, open[f][3].y, open[f][3].z, tip.x, tip.y, tip.z, k.x, k.y, k.z);
        }
        for (int f = 0; f < 5; f++) {
            for (int i = 0; i < 3; i++) {
                const int a = s.finger[f][i];
                const float want_len = i < 2 ? len(g_rig.bind[s.finger[f][i + 1]].p - g_rig.bind[a].p)
                                             : len(g_rig.local[a + 1].p);
                seg = std::max(seg, std::fabs(len(fist[f][i + 1] - fist[f][i]) - want_len));
                seg = std::max(seg, std::fabs(len(bent[f][i + 1] - bent[f][i]) - want_len));
            }
        }
        // the thumb: across the palm toward the little finger's knuckle, not toward the back of the hand
        const V tmove = fist[0][3] - open[0][3];
        const float across = dot(tmove, unit(open[4][0] - open[0][0]));
        std::printf("      thumb: tip moved %.2f across the palm toward the little finger, %.2f toward the back\n", across,
                    tmove.y);
        check(flat, "curl 0: the four fingers straight, in the palm's plane");
        bool thumb_level = true;
        for (int i = 0; i < 3; i++) thumb_level = thumb_level && std::fabs(unit(open[0][i + 1] - open[0][i]).y) < 0.02f;
        check(thumb_level, "curl 0: the thumb straight and level with the palm (a hand laid on a wall lies on it)");
        check(fist_ok, "a fist: every finger's tip curled back past its knuckle to the palm's side");
        check(mono, "every finger turns toward the palm all the way from open to a fist");
        check(across > 3.0f && fist[0][3].y < -1.5f, "the thumb curls across the palm (its tip stays on the palm's side)");
        check(back_ok, "below 0 (kCurlLeast) the fingers bend back");
        bool same = true;
        for (int f = 0; f < 5; f++) {
            for (int i = 0; i < 4; i++) same = same && len(wild[f][i] - fist[f][i]) < 0.01f;
        }
        check(same, "a curl past 1 is drawn as a fist");
        check(seg < 0.02f, "the finger bones keep their lengths");
        bool signs = g_rig.side[0].fsign[0] == g_rig.side[1].fsign[0];
        check(signs, "the thumbs curl the same way about their own Z, left and right (mirror images)");
    }

    // ---- vr/overlay.cpp's hand (the touch's: build/tests/overlay_hand.inc, its tables and finger_points word for word,
    // made by tools/test_ik.py) is the hand skin_ik poses: each finger's joints and tip at several curls, in the glove's
    // frame (+X the back, +Y back x fingers, -Z the fingers, the wrist joint at 0.095 m; 1 m = 100 units at size 1).
    // His left is drawn by the touch as the right mirrored (hand_in_grip): its +Y there is fingers x back.
    {
        fresh();
        build(p0);
        Targets t = base_targets(face0);
        float worst[2] = {0, 0};
        const float curls[] = {kCurlLeast, -0.1f, 0.0f, 0.25f, 0.5f, 0.75f, 1.0f};
        for (int side = 0; side < 2; side++) {
            const Side& s = g_rig.side[side];
            const V want = g_w[s.upper].p + face0 * 25.0f - V{0, 0, 20};
            for (float c : curls) {
                t.hand[0] = t.hand[1] = Hand{};
                t.hand[side] = hand_at(side, want, M3{}, c);
                for (int i = 0; i < 30; i++) frame(t);
                const M3 hr = g_f[s.hand].r;
                const V fx = hand_fingers_world(side, hr), bk = hand_back_world(side, hr);
                const V gy = cross(bk, fx) * (side == 1 ? 1.0f : -1.0f);
                for (int f = 0; f < 5; f++) {
                    ov_hand::Vec3 o[4];
                    ov_hand::finger_points(f, c, 1.0f, o);
                    for (int i = 0; i < 4; i++) {
                        const V d = g_f[i < 3 ? s.finger[f][i] : s.finger[f][2] + 1].p - g_f[s.hand].p;
                        const V g{dot(d, bk), dot(d, gy), 9.5f - dot(d, fx)};
                        worst[side] = std::max(worst[side], len(g - V{o[i].x, o[i].y, o[i].z} * 100.0f));
                    }
                }
            }
        }
        std::printf("      the touch's hand against his posed hand (curls %.1f..1): right %.3f units, left %.3f\n",
                    kCurlLeast, worst[1], worst[0]);
        check(worst[1] < 0.05f, "vr/overlay.cpp's hand is his right hand as skin_ik poses it, at every curl");
        check(worst[0] < 0.05f, "and mirrored, his left (the skeleton's left is its right mirrored)");
        const float least = ov_hand::kBackMost;
        check(least == kCurlLeast, "the touch bends a finger back no further than skin_ik draws (kBackMost = kCurlLeast)");
    }

    // ---- his other draws: the same palette, a part of it
    {
        fresh();
        build(p0);
        Targets t = base_targets(face0);
        t.hand[0] = hand_at(0, g_w[g_rig.side[0].upper].p + face0 * 25.0f - V{0, 0, 20}, M3{}, 0.3f);
        for (int i = 0; i < 20; i++) frame(t);
        static float first[kMaxPalette * 16], second[kMaxPalette * 16], part_in[20 * 16], part_out[20 * 16];
        std::memcpy(first, g_tout, sizeof first);
        check(pose(MeshKey{}, g_tbones, kSlots_n, nullptr, nullptr, nullptr, second) &&
                  std::memcmp(first, second, kSlots_n * 64) == 0,
              "the same palette again this frame: the same posed palette");
        // a part of him drawn with 20 of his matrices in another order
        for (int i = 0; i < 20; i++) std::memcpy(part_in + i * 16, g_tbones + (53 - i * 2) * 16, 64);
        const bool any = pose(MeshKey{}, part_in, 20, nullptr, nullptr, nullptr, part_out);
        bool same = true;
        for (int i = 0; i < 20; i++) same = same && std::memcmp(part_out + i * 16, first + (53 - i * 2) * 16, 64) == 0;
        check(any && same, "a part of him with his matrices in another order gets the same posed matrices");
    }

    // ---- the limbs for SpaceWarp (and the touch): his left arm posed to a hand, a crouch, turned to a view
    {
        fresh();
        build(p0);
        Targets t = base_targets(mul(axis_angle(V{0, 0, 1}, 0.5f), face0));
        put(V{0, 0, -15}, t.lean);
        const V hand_to = g_w[g_rig.side[0].upper].p + face0 * 25.0f - V{0, 0, 20};
        t.hand[0] = hand_at(0, hand_to, M3{}, 0.4f);
        for (int i = 0; i < 30; i++) frame(t);
        float a[16][3], b[16][3], rad[16];
        const int n = body_limbs(a, b, rad, 16);
        bool fine = n == 11;
        for (int i = 0; i < n; i++) fine = fine && finite(vec(a[i])) && finite(vec(b[i])) && rad[i] > 0;
        check(fine, "11 limbs (the head hidden), all finite");
        // (0.6.1: the upper arm stretched as posed, at least his own, at most kStretchMost's part)
        const float lu = len(vec(b[0]) - vec(a[0]));
        check(std::fabs(lu - len(g_f[g_rig.side[0].ft].p - g_f[g_rig.side[0].upper].p)) < 0.05f &&
                  lu > g_rig.side[0].l_upper - 0.05f &&
                  lu < g_rig.side[0].l_upper * (1 + (kStretchMost - 1) * kUpperShare) + 0.05f &&
                  std::fabs(len(vec(b[8]) - vec(a[8])) - g_rig.side[0].l_calf) < 0.05f,
              "the limbs are his bones (upper arm as stretched, shin)");
        check(len(vec(a[0]) - g_f[g_rig.side[0].upper].p) < 0.01f && len(vec(a[1]) - g_f[g_rig.side[1].upper].p) < 0.01f &&
                  len(vec(a[6]) - g_f[g_rig.side[0].thigh].p) < 0.01f && len(vec(a[10]) - g_f[g_rig.pelvis].p) < 0.01f,
              "the order: upper arms, forearms, hands, thighs, shins, torso");
        const float want_r[12] = {5.5f, 5.5f, 4.5f, 4.5f, 4.5f, 4.5f, 8.0f, 8.0f, 6.0f, 6.0f, 15.0f, 11.0f};
        bool radii = true;
        for (int i = 0; i < n; i++) radii = radii && std::fabs(rad[i] - want_r[i]) < 1e-4f;
        check(radii, "the radii (cm): upper arms 5.5, forearms 4.5, hands 4.5, thighs 8, shins 6, torso 15");
        const Side& L = g_rig.side[0];
        const Side& R = g_rig.side[1];
        const int ends[11][2] = {{L.upper, L.ft}, {R.upper, R.ft}, {L.ft, L.hand}, {R.ft, R.hand},
                                 {L.hand, L.finger[2][1]}, {R.hand, R.finger[2][1]}, {L.thigh, L.calf},
                                 {R.thigh, R.calf}, {L.calf, L.foot}, {R.calf, R.foot}, {g_rig.pelvis, g_rig.neck}};
        bool at = true;
        for (int i = 0; i < 11 && i < n; i++) {
            at = at && len(vec(a[i]) - g_f[ends[i][0]].p) < 0.01f && len(vec(b[i]) - g_f[ends[i][1]].p) < 0.01f;
        }
        check(at, "every limb runs between his posed joints (shoulder-elbow-wrist-middle finger, hip-knee-ankle, pelvis-neck)");
        check(n >= 3 && len(vec(b[2]) - hand_to) < 0.2f && vec(a[10]).z < g_w[g_rig.pelvis].p.z - 10.0f,
              "the limbs are as posed: his left forearm ends at the player's wrist, the torso lowered by the crouch");
        check(body_limbs(a, b, rad, 4) == 4, "at most `max`");
        begin_frame(++g_fr);
        check(body_limbs(a, b, rad, 16) == 0, "0 on a frame where nothing was posed");
        Targets shown = t;
        shown.hide_head = false;
        frame(shown);
        check(body_limbs(a, b, rad, 16) == 12, "12 with the head drawn");
    }

    // ---- 0.6.3 his mask's lens, drawn with the head's matrix alone BEFORE his body in a frame: it goes with the head
    {
        fresh();
        build(p0);
        Targets t = base_targets(face0);
        int slot = -1, far_slot = -1;
        for (int s = 0; s < kSlots_n; s++) {
            if (g_rig.joint_of_slot[s] == g_rig.head) slot = s;
            if (g_rig.joint_of_slot[s] == g_rig.side[0].hand) far_slot = s;
        }
        check(slot >= 0 && far_slot >= 0, "his head's and hand's slots are there");
        float one[32], got[32];
        auto draw = [&](const Targets& with, int s, int count) {
            g_now += kDt;
            g_clock_override = g_now;
            begin_frame(++g_fr);
            set_targets(with);
            for (int k = 0; k < count; k++) std::copy(g_tbones + s * 16, g_tbones + s * 16 + 16, one + k * 16);
            return pose(MeshKey{}, one, count, nullptr, nullptr, nullptr, got);
        };
        const long was = status().pieces_hidden;
        bool gone = draw(t, slot, 1);
        for (int i = 0; i < 12; i++) gone = gone && got[i] == 0;
        check(gone && len(V{got[12], got[13], got[14]} - vec(t.head)) < 1e-3f && status().pieces_hidden == was + 1,
              "the lens before his body: gathered at the head joint (not seen)");
        check(draw(t, slot, 2), "two matrices of the head's: the same");
        g_tbones[far_slot * 16 + 12] += 20;  // (an arm off the rest pose, as in any real one)
        check(!draw(t, far_slot, 1), "a piece on his hand is left as it is");
        g_tbones[far_slot * 16 + 12] -= 20;
        Targets shown = t;
        shown.hide_head = false;
        check(!draw(shown, slot, 1), "third person, his head seen: the lens too");
        Targets other = t;
        other.head[0] += 100;  // another man's head, a metre off
        check(!draw(other, slot, 1), "another's piece is left as it is");
        check(frame(t), "and his body after it is posed as ever");
    }

    // ---- a mirrored world: the player's left hand is his right
    {
        fresh();
        build(p0);
        Targets t = base_targets(face0);
        t.mirrored = true;
        const Side& r = g_rig.side[1];
        const V want = g_w[r.upper].p + face0 * 25.0f - V{0, 0, 20};
        t.hand[0] = hand_at(1, want, M3{}, 0);
        for (int i = 0; i < 30; i++) frame(t);
        check(len(g_f[r.hand].p - want) < 0.2f && status().posed[0], "mirrored: the player's left hand moves his right arm");
    }

    // ---- a hand passing straight through his shoulder (the player's hand at his own chest can be at Spider-Man's
    // shoulder): the shoulder-wrist way would turn half round in a frame (session 16: an elbow 41 units in a frame)
    {
        fresh();
        build(p0);
        Targets t = base_targets(face0);
        const Side& s = g_rig.side[1];
        frame(t);
        const V sh0 = g_f[s.upper].p;
        float most = 0, nearest = 1e9f;
        Fr prev[kJoints_n];
        for (int i = 0; i < 90; i++) {
            const V w = sh0 + face0 * (30.0f - 60.0f * i / 89.0f) + V{0, 0, 0.5f};  // 2.4 m/s, through the shoulder
            t.hand[1] = hand_at(1, w, M3{}, 0.3f);
            frame(t);
            if (i > 20) {
                for (int j = 0; j < kJoints_n; j++) {
                    if (g_rig.slot[j] >= 0 && j != g_rig.head) most = std::max(most, len(g_f[j].p - prev[j].p));
                }
            }
            nearest = std::min(nearest, len(g_f[s.hand].p - g_f[s.upper].p));
            for (int j = 0; j < kJoints_n; j++) prev[j] = g_f[j];
        }
        const float reach = len(g_w[s.ft].p - g_w[s.upper].p) + len(g_w[s.hand].p - g_w[s.ft].p);
        std::printf("      a hand through his shoulder: the most a joint moved in a frame %.2f; the wrist %.1f from it at "
                    "the nearest (reach %.1f)\n", most, nearest, reach);
        // the hand moves 2.4 m/s = 3.3 units a frame; the arm's way turns at most 20/s = 0.28 rad a frame, at most the
        // whole reach (55) out: 15 a frame. A flip moved the elbow 41.
        check(most < 16.0f && nearest > 0.28f * reach, "a hand through his shoulder: no jump, the arm never folds through itself");
    }

    // ---- body_follow false (the neck camera): nothing but the head's hiding; switched off while posed, it eases back
    {
        fresh();
        build(p0);
        const V view = mul(axis_angle(V{0, 0, 1}, 1.4f), face0);
        Targets t = base_targets(view);
        t.body_follow = false;
        put(V{10, -5, -30}, t.lean);
        for (int h = 0; h < 2; h++) {
            t.hand[h] = hand_at(h, g_w[g_rig.side[h].upper].p + face0 * 25.0f - V{0, 0, 20}, M3{}, 0.8f);
        }
        float ep = 0, er = 0;
        int ej = -1;
        bool none = true;
        for (int i = 0; i < 30; i++) {
            frame(t);
            for (int j = 0; j < kJoints_n; j++) {
                if (g_rig.desc[g_rig.head][j]) continue;  // the hidden head (and what hangs from it: read back as nothing)
                if (len(g_f[j].p - g_w[j].p) > ep) ep = len(g_f[j].p - g_w[j].p), ej = j;
                er = std::max(er, rot_err(g_f[j].r, g_w[j].r));
            }
            none = none && !status().posed[0] && !status().posed[1] && !status().body && status().head_hidden;
        }
        std::printf("      body_follow off: worst joint %.4f units (%s), %.5f rad from the game's\n", ep,
                    ej >= 0 ? kJoints[ej].name : "-", er);
        check(ep < 0.05f && er < 2e-3f, "body_follow off: every joint the game's (turn, lean, arms, legs: none)");
        check(none, "body_follow off: the head still hidden, status says so; no arm, no body posed");
        float a[16][3], b[16][3], rad[16];
        check(body_limbs(a, b, rad, 16) == 11, "body_follow off: his limbs (as the game drew him) still given");
        // on, then off while posed: eased back, no jump
        t.body_follow = true;
        for (int i = 0; i < 40; i++) frame(t);
        check(status().body && status().posed[0] && status().posed[1], "body_follow on: his body and arms follow");
        t.body_follow = false;
        float most = 0;
        Fr prev[kJoints_n];
        for (int j = 0; j < kJoints_n; j++) prev[j] = g_f[j];
        for (int i = 0; i < 30; i++) {
            frame(t);
            for (int j = 0; j < kJoints_n; j++) {
                if (g_rig.slot[j] < 0 || j == g_rig.head) continue;
                most = std::max(most, len(g_f[j].p - prev[j].p));
                prev[j] = g_f[j];
            }
        }
        ep = 0;
        for (int j = 0; j < kJoints_n; j++) {
            if (!g_rig.desc[g_rig.head][j]) ep = std::max(ep, len(g_f[j].p - g_w[j].p));
        }
        std::printf("      body_follow switched off: the most a joint moved in a frame %.2f; then %.4f from the game's\n",
                    most, ep);
        // the 80 degree turn alone moves a joint up to 12.4 a frame (above); the arms and the crouch ease out with it
        check(most < 16.0f && ep < 0.05f, "body_follow switched off: eased back to the game's (no faster than the turn and arms' eases)");
    }

    // ---- a half turn: the view straight behind him, standing (the fastest ease there is)
    {
        fresh();
        build(p0);
        const V view = mul(axis_angle(V{0, 0, 1}, 179.0f * kDeg), face0);
        Targets t = base_targets(view);
        float most = 0, worst_rate = 0;
        Fr prev[kJoints_n];
        frame(t);
        for (int j = 0; j < kJoints_n; j++) prev[j] = g_f[j];
        for (int i = 0; i < 60; i++) {
            frame(t);
            for (int j = 0; j < kJoints_n; j++) {
                if (g_rig.slot[j] < 0 || j == g_rig.head) continue;
                const float st = len(g_f[j].p - prev[j].p);
                most = std::max(most, st);
                // its step against its distance from the head's vertical: the turn's rate (radians a frame)
                const float rr = len(perp(prev[j].p - g_w[g_rig.head].p, V{0, 0, 1}));
                if (rr > 20.0f) worst_rate = std::max(worst_rate, st / rr);
                prev[j] = g_f[j];
            }
        }
        const float ap = angle_about(face0, facing(g_f[g_rig.pelvis], g_rig.face_pelvis, V{0, 0, 1}), V{0, 0, 1}) / kDeg;
        std::printf("      a half turn: the most a joint moved in a frame %.2f units (%.3f rad a frame); turned %.1f deg\n",
                    most, worst_rate, ap);
        // From a fresh start the turn is the 25/s spring's angle times the whole body's own ease in (smoothstep over
        // 0.15 s): that product peaks at 29.5 rad/s, 0.41 rad a frame; the body's blend carries the joints along chords
        // (its root's place is blended straight), so a joint's step against its distance from his head's vertical reads
        // a little more. 0.45 bounds it.
        check(worst_rate < 0.45f && std::fabs(std::fabs(ap) - 179.0f) < 2.0f,
              "a half turn: eased (no joint faster than 0.45 rad a frame about his head), and done");
    }

    // ---- random animation, places, scales, hands, leans, states: never NaN, the bones keep their lengths
    {
        std::mt19937 rng(1234);
        std::uniform_real_distribution<float> u(-1, 1);
        bool fine = true;
        float worst_len = 0, worst_step = 0;
        int worst_trial = -1, worst_frame = -1, worst_joint = -1;
        int spikes = 0;
        float worst_spike = 0;
        char spike_at[96] = "";
        for (int trial = 0; trial < 200; trial++) {
            fresh();
            Pose p;
            p.yaw = u(rng) * kPi;
            p.sc = trial % 3 == 0 ? 1.1f : 1.0f;
            p.at = V{u(rng) * 5000, u(rng) * 5000, u(rng) * 500};
            for (int j = 0; j < kJoints_n; j++) {
                const float amt = (j == g_rig.root) ? 0.4f : 0.5f;
                p.extra[j] = axis_angle(unit(V{u(rng), u(rng), u(rng)}), amt * u(rng));
            }
            build(p);
            const V view = unit(V{u(rng), u(rng), 0.0f});
            Targets t = base_targets(len(view) > 0.1f ? view : V{1, 0, 0});
            t.body_state = trial % 4;
            put(V{u(rng), u(rng), u(rng)} * 35.0f, t.lean);
            for (int h = 0; h < 2; h++) {
                const Side& s = g_rig.side[h];
                if (trial % 5 == 4 && h == 1) continue;
                t.hand[h] = hand_at(h, g_w[s.upper].p + V{u(rng), u(rng), u(rng)} * 60.0f,
                                    axis_angle(unit(V{u(rng), u(rng), u(rng)}), u(rng) * 3.0f), (u(rng) + 1) / 2);
            }
            // each slotted joint's step every frame (the head left out: hidden), for the jump check below
            static float steps[30][kJoints_n];
            Fr prev[kJoints_n];
            int frames = 0;
            for (int i = 0; i < 30; i++) {
                if (!frame(t)) {
                    fine = false;
                    break;
                }
                fine = fine && all_finite(g_tout, kSlots_n * 16);
                worst_len = std::max(worst_len, lengths_err(g_f, p.sc));
                for (int j = 0; j < kJoints_n; j++) {
                    steps[i][j] = i > 0 ? len(g_f[j].p - prev[j].p) : 0.0f;
                    if (i > 0 && g_rig.slot[j] >= 0 && j != g_rig.head && steps[i][j] > worst_step) {
                        worst_step = steps[i][j];
                        worst_trial = trial, worst_frame = i, worst_joint = j;
                    }
                    prev[j] = g_f[j];
                }
                frames = i + 1;
            }
            spikes += count_spikes(steps, frames, trial, worst_spike, spike_at);
        }
        std::printf("      200 random poses x 30 frames: lengths worst %.3f units, a joint's most in a frame %.2f (trial %d "
                    "state %d, frame %d, %s); %d jumps (the worst step %.2f times its neighbours'%s)\n",
                    worst_len, worst_step, worst_trial, worst_trial % 4, worst_frame,
                    worst_joint >= 0 ? kJoints[worst_joint].name : "-", spikes, worst_spike, spike_at);
        check(fine, "random poses: always his, never NaN");
        check(worst_len < 0.1f, "random poses: upper arm, forearm, thigh and calf keep their lengths");
        check(spikes == 0, "random poses: no joint jumps (no frame's step over twice the steps either side of it + 2 units)");
        // The fastest any ease moves a joint: the whole body's half turn on the 25/s spring, pi * 25 / e = 28.9 rad/s,
        // 0.40 rad a frame, at his farthest joint from his head (his toes: 2.1 m at scale 1.1) = 84 units a frame.
        // (Session 16's first bound, 45, was below this: a view behind him turns him that fast by design.)
        check(worst_step < 88.0f, "random poses: no joint faster than a half turn eased in 0.15 s (88 units a frame)");
    }

    // ---- moving targets: the hands on random smooth paths, the view turning, the lean moving, the state and the
    // hands' tracking changing now and then: no jumps, never NaN
    {
        std::mt19937 rng(99);
        std::uniform_real_distribution<float> u(-1, 1);
        bool fine = true;
        int spikes = 0;
        float worst_spike = 0, worst_len = 0;
        char spike_at[96] = "";
        for (int trial = 0; trial < 60; trial++) {
            fresh();
            Pose p;
            p.yaw = u(rng) * kPi;
            for (int j = 0; j < kJoints_n; j++) p.extra[j] = axis_angle(unit(V{u(rng), u(rng), u(rng)}), 0.3f * u(rng));
            build(p);
            V centre[2], radius[2], spin[2];
            float rate[2];
            for (int h = 0; h < 2; h++) {
                centre[h] = g_w[g_rig.side[h].upper].p + V{u(rng), u(rng), u(rng)} * 35.0f;
                radius[h] = V{u(rng), u(rng), u(rng)} * 30.0f;
                spin[h] = unit(V{u(rng), u(rng), u(rng)});
                rate[h] = 2.0f + 4.0f * (u(rng) + 1);  // radians a second round the path (up to ~3 m/s)
            }
            const float view0 = u(rng) * kPi, view_rate = u(rng) * 3.0f;
            static float steps[120][kJoints_n];
            Fr prev[kJoints_n];
            int frames = 0;
            for (int i = 0; i < 120; i++) {
                const float tt = i * kDt;
                const V view = mul(axis_angle(V{0, 0, 1}, view0 + view_rate * tt), V{0, -1, 0});
                Targets t = base_targets(view);
                t.body_state = (i / 40 + trial) % 4;
                put(V{std::sin(tt * 3.0f) * 20.0f, std::cos(tt * 2.0f) * 15.0f, -10.0f + 10.0f * std::sin(tt * 4.0f)},
                    t.lean);
                for (int h = 0; h < 2; h++) {
                    if ((i / 30 + h + trial) % 4 == 3) continue;  // this hand not tracked for a while
                    const V w = centre[h] + mul(axis_angle(spin[h], rate[h] * tt), radius[h]);
                    t.hand[h] = hand_at(h, w, axis_angle(spin[h], 0.7f * rate[h] * tt), 0.5f + 0.5f * std::sin(tt * 5.0f));
                }
                if (!frame(t)) {
                    fine = false;
                    break;
                }
                fine = fine && all_finite(g_tout, kSlots_n * 16);
                worst_len = std::max(worst_len, lengths_err(g_f, p.sc));
                for (int j = 0; j < kJoints_n; j++) {
                    steps[i][j] = i > 0 ? len(g_f[j].p - prev[j].p) : 0.0f;
                    prev[j] = g_f[j];
                }
                frames = i + 1;
            }
            spikes += count_spikes(steps, frames, trial, worst_spike, spike_at);
        }
        std::printf("      60 moving runs x 120 frames: lengths worst %.3f; %d jumps (the worst step %.2f times its "
                    "neighbours'%s)\n", worst_len, spikes, worst_spike, spike_at);
        check(fine && worst_len < 0.1f, "moving targets: always his, never NaN, the bones their lengths");
        check(spikes == 0, "moving targets: no joint jumps");
    }

    // ---- 0.6.1: his arm as long as the player's. The wrist on the controller wherever the player's hand is within the
    // longest arm (kStraight of kStretchMost's reach from his shoulder); the reach learned as the hand goes out, ebbing
    // back slowly while it stays in; status gives the drawn wrist and line of each settled hand
    {
        fresh();
        build(p0);
        g_reach_k = kStretchFirst;
        Targets t = base_targets(face0);
        const Side& s = g_rig.side[0];
        const V left = cross(V{0, 0, 1}, face0);
        const float arm = s.l_upper + s.l_fore;
        // a hand held out 60 cm (his own arm is 44): the wrist on it at once (the stretch it needs), the reach learned
        const V out60 = g_w[s.upper].p + unit(face0 * 1.0f + left * 0.25f - V{0, 0, 0.3f}) * 60.0f;
        t.hand[0] = hand_at(0, out60, M3{}, 0.2f);
        float worst = 0;
        for (int i = 0; i < 80; i++) {
            frame(t);
            if (i >= 14) worst = std::max(worst, len(g_f[s.hand].p - out60));
        }
        const float learned = g_reach_k;
        // (the clavicle turned toward the far hand brings his shoulder a little nearer it)
        const float need = len(out60 - g_f[s.upper].p) / (kStraight * arm);
        std::printf("      a hand 60 cm out: the wrist %.3f units off at most once eased in; the reach learned %.3f (%.1f cm; "
                    "it needs %.3f)\n", worst, learned, learned * arm, need);
        check(worst < 0.05f, "a hand 60 cm out (his arm 44): the wrist on the controller (under 0.5 mm)");
        check(need > 1.28f && std::fabs(learned - need) < 0.01f, "and the player's reach learned from it in about a second");
        const Status st = status();
        check(st.settled[0] && !st.settled[1] && len(vec(st.wrist[0]) - g_f[s.hand].p) < 0.01f &&
                  dot(vec(st.line[0]), unit(vec(t.hand[0].fingers))) > 0.999f && std::fabs(st.reach - learned * arm) < 0.01f,
              "status: that hand settled, its drawn wrist and line, the reach");
        // the hand back in, 35 cm: the wrist still on it (the elbow bent more); the reach ebbs over a minute
        const V in35 = g_w[s.upper].p + unit(face0 * 1.0f + left * 0.3f - V{0, 0, 0.6f}) * 35.0f;
        t.hand[0] = hand_at(0, in35, M3{}, 0.2f);
        worst = 0;
        for (int i = 0; i < 72 * 60; i++) {
            frame(t);
            if (i >= 30) worst = std::max(worst, len(g_f[s.hand].p - in35));
        }
        std::printf("      the hand 35 cm out for a minute: the wrist %.3f units off at most; the reach %.3f\n", worst,
                    g_reach_k);
        check(worst < 0.05f, "a hand 35 cm out: the wrist on the controller");
        const float left_of = (g_reach_k - kStretchFirst) / (learned - kStretchFirst);  // e^-0.5 for one arm's minute
        check(left_of > 0.55f && left_of < 0.66f, "the reach ebbs slowly while the hands stay in (kReachEbb)");
        // random places within the longest arm: the wrist on the controller every time
        std::mt19937 rng(7);
        std::uniform_real_distribution<float> u(-1, 1);
        worst = 0;
        int n = 0;
        for (int k = 0; k < 150; k++) {
            V d = V{u(rng), u(rng), u(rng)};
            if (len(d) < 0.2f) continue;
            d = unit(d);
            if (dot(d, face0) < -0.3f) d = d - face0 * (2.0f * dot(d, face0));  // not through his own chest
            const float r = 30.0f + 32.0f * (0.5f + 0.5f * u(rng));             // 30 to 62 cm
            const V want = g_w[s.upper].p + d * r;
            t.hand[0] = hand_at(0, want, axis_angle(d, u(rng)), 0.3f);
            for (int i = 0; i < 40; i++) frame(t);
            worst = std::max(worst, len(g_f[s.hand].p - want));
            n++;
        }
        std::printf("      %d random hands 30 to 62 cm out: the wrist %.3f units off at most\n", n, worst);
        check(worst < 0.1f, "random hands within the longest arm: the wrist on the controller (under 1 mm)");
        g_reach_k = kStretchFirst;
    }

    // ---- 0.6.1: in the air the turn is about his heading, not the pelvis's front: a flip (pitched forward 0, 60, 120
    // degrees) turns him the same way (the front alone points backwards past 90 degrees of a flip)
    {
        const V view = mul(axis_angle(V{0, 0, 1}, 1.4f), face0);  // 80 degrees to his left
        float turned[3] = {};
        const float pitch[3] = {0.0f, 60.0f, 120.0f};
        for (int k = 0; k < 3; k++) {
            fresh();
            Pose p = p0;
            const Fr& b = g_rig.bind[g_rig.root];
            p.extra[g_rig.root] = mul(mul(tr(b.r), axis_angle(V{1, 0, 0}, pitch[k] * kDeg)), b.r);
            build(p);
            Targets t = base_targets(view);
            t.body_state = 2;
            for (int i = 0; i < 60; i++) frame(t);
            turned[k] = status().turned;
        }
        std::printf("      in the air, pitched 0, 60, 120 deg: turned %.1f, %.1f, %.1f deg toward the view\n", turned[0],
                    turned[1], turned[2]);
        check(std::fabs(turned[0] - 80) < 2 && std::fabs(turned[1] - 80) < 2 && std::fabs(turned[2] - 80) < 2,
              "in the air: a flip turns him toward the player's chest the same way (his heading kept)");
    }

    // ---- 0.6.1: on a wall lying along it (his long axis level): the pelvis the game's, the chest twisted about his
    // own long axis toward the player's chest, 50 degrees at most; the axis itself kept
    {
        fresh();
        Pose p = p0;
        const Fr& b = g_rig.bind[g_rig.root];
        p.extra[g_rig.root] = mul(mul(tr(b.r), axis_angle(V{1, 0, 0}, 90.0f * kDeg)), b.r);  // face down, head forward
        build(p);
        const V axis0 = unit(g_w[g_rig.neck].p - g_w[g_rig.pelvis].p);
        const V left = cross(V{0, 0, 1}, face0);
        Targets t = base_targets(left);  // the player's chest: his left, level (square to his long axis)
        t.body_state = 3;
        for (int i = 0; i < 60; i++) frame(t);
        const V axis1 = unit(g_f[g_rig.neck].p - g_f[g_rig.pelvis].p);
        const V f0 = unit(perp(mul(g_w[g_rig.spine2].r, g_rig.face_spine2), axis0));
        const V f1 = unit(perp(mul(g_f[g_rig.spine2].r, g_rig.face_spine2), axis0));
        const float tw = angle_about(f0, f1, axis0) / kDeg, want = angle_about(f0, left, axis0) / kDeg;
        const float pelvis = rot_err(g_f[g_rig.pelvis].r, g_w[g_rig.pelvis].r) / kDeg;
        std::printf("      lying on a wall: the axis level %.2f; the chest twisted %.1f deg about it (the view %.1f), the "
                    "pelvis %.2f deg off, the axis %.2f deg off\n", std::fabs(dot(axis0, V{0, 0, 1})), tw, want, pelvis,
                    std::acos(std::clamp(dot(axis0, axis1), -1.0f, 1.0f)) / kDeg);
        check(std::fabs(dot(axis0, V{0, 0, 1})) < 0.2f && std::fabs(std::fabs(tw) - 50) < 3 && tw * want > 0 &&
                  pelvis < 0.5f && dot(axis0, axis1) > std::cos(3.0f * kDeg),
              "lying on a wall: the chest twisted about his own long axis toward the view (50 deg), the pelvis the game's");
    }

    std::printf("%s: %d failed\n", g_fail == 0 ? "ALL PASS" : "FAILED", g_fail);
    return g_fail == 0 ? 0 : 1;
}
