// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: the body's gestures (src/native/vr/motion.cpp) driven with made-up controller paths on the PC.
// Build and run: python -I tools/test_motion.py (clang++ from LLVM for Windows). Exit 0 when every case holds.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <vector>
#include <cstdio>
#include <functional>
#include <string>

#include "vr/motion.h"

namespace tvr {
void logf(int, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::vprintf(fmt, ap);
    va_end(ap);
    std::printf("\n");
}
}  // namespace tvr

using namespace tvr;
using quest::Vec3;

namespace {

float kDt = 1.0f / 72.0f;                       // run()'s frame
std::function<void(MotionInput&)> g_tweak;      // what else the game says this frame
bool g_left_click = false, g_right_click = false;
int g_failed = 0;
bool g_b_button = false;  // the B button held in run()'s frames
bool g_a_button = false;  // 0.6.4: the A button held in run()'s frames
float g_stick_x = 0, g_stick_y = 0;  // 0.6.4: the left stick in run()'s frames

struct HandPose {
    Vec3 pos{0.2f, 1.3f, -0.2f};
    float grip = 0, trigger = 0;
    bool finger = false;  // first finger on the trigger
    quest::Quat aim{0, 0, 0, 1};  // the aim pose's turn (identity: pointing along -z, the room's forward)
};

struct Result {
    int punches[2] = {0, 0};
    int thwips[2] = {0, 0};
    int counters[2] = {0, 0};
    int dodges = 0;
    int x_frames = 0, y_frames = 0, b_frames = 0;
    int l2_frames = 0, r1_frames = 0, r2_frames = 0, x_presses = 0;
    bool x_was = false;
    // 0.6.4 Physics swinging
    int shots[2] = {0, 0}, pulled[2] = {0, 0}, let_go[2] = {0, 0};
    double pulled_at = -1, r2_first = -1, r2_last = -1;
    Vec3 shot_dir;
    int flips[8] = {};                  // 0.6.4: flips begun of each kind (MotionEvents.flip)
    double first_flip_at = -1;
    double first_punch_at = -1;
    float peak = 0;
    // the hands' lines for the game's target
    int aim_frames[2][3] = {};          // frames each hand had a line of each kind
    int punch_aim_before_x[2] = {0, 0}; // frames with a punch line before the game's X was first pressed
    AimLine last_aim[2];                // the last line each hand had
};

const quest::Pose kStillHead{Vec3{0, 1.6f, 0}, quest::Quat{0, 0, 0, 1}};

// A run: `frames` frames; `at(t, hand)` gives each hand's pose at time t, `head(t)` the head's (still, if none).
Result run(Motion& m, int frames, const std::function<HandPose(double, int)>& at, bool combat, double& clock,
           const std::function<quest::Pose(double)>& head = {}) {
    Result r;
    bool x_seen = false;
    for (int f = 0; f < frames; f++) {
        quest::FrameInfo fi;
        fi.views_valid = true;
        fi.head = head ? head(f * kDt) : kStillHead;
        for (int h = 0; h < 2; h++) {
            const HandPose p = at(f * kDt, h);
            fi.hand_valid[h] = true;
            fi.hand_grip[h].position = p.pos;
            fi.hand_grip[h].orientation = quest::Quat{0, 0, 0, 1};
            fi.hand_aim[h] = quest::Pose{p.pos, p.aim};
            (h == 0 ? fi.controls.left_grip : fi.controls.right_grip) = p.grip;
            (h == 0 ? fi.controls.left_trigger : fi.controls.right_trigger) = p.trigger;
            (h == 0 ? fi.controls.left_first_touch : fi.controls.right_first_touch) = p.finger;
        }
        fi.controls.b = g_b_button;
        fi.controls.a = g_a_button;
        fi.controls.left_x = g_stick_x;
        fi.controls.left_y = g_stick_y;
        fi.controls.left_click = g_left_click;
        fi.controls.right_click = g_right_click;
        MotionInput in;
        in.fi = &fi;
        in.now = clock;
        in.dt = kDt;
        in.play = true;
        in.combat = combat;
        in.pose_dt = kDt;
        if (g_tweak) g_tweak(in);
        PadOut out;
        const MotionEvents ev = m.update(in, out);
        if (out.value[15] > 0) x_seen = true;
        for (int h = 0; h < 2; h++) {
            if (ev.punched[h]) {
                r.punches[h]++;
                if (r.first_punch_at < 0) r.first_punch_at = f * kDt;
                r.peak = std::max(r.peak, ev.punch_peak[h]);
            }
            if (ev.thwipped[h]) r.thwips[h]++;
            if (ev.countered[h]) r.counters[h]++;
            if (ev.web_shot[h]) r.shots[h]++, r.shot_dir = ev.shot_line[h].dir;
            if (ev.web_pulled[h]) r.pulled[h]++, r.pulled_at = f * kDt;
            if (ev.web_let_go[h]) r.let_go[h]++;
            const int k = ev.aim[h].kind;
            if (k > 0 && k < 3) {
                r.aim_frames[h][k]++;
                r.last_aim[h] = ev.aim[h];
                if (k == kAimPunch && !x_seen) r.punch_aim_before_x[h]++;
            }
        }
        if (ev.dodged) r.dodges++;
        if (ev.flip > 0 && ev.flip < 8) {
            r.flips[ev.flip]++;
            if (r.first_flip_at < 0) r.first_flip_at = f * kDt;
        }
        if (out.value[15] > 0) r.x_frames++;
        if (out.value[13] > 0) r.y_frames++;
        if (out.value[16] > 0) r.b_frames++;
        if (out.value[1] > 0) r.l2_frames++;
        if (out.value[12] > 0) r.r1_frames++;
        if (out.value[2] > 0) {
            r.r2_frames++;
            if (r.r2_first < 0) r.r2_first = f * kDt;
            r.r2_last = f * kDt;
        }
        if (out.value[15] > 0 && !r.x_was) r.x_presses++;
        r.x_was = out.value[15] > 0;
        clock += kDt;
    }
    return r;
}

// The head with its neck at `neck`, turned `yaw` radians about the vertical (the neck stays put: quest::neck_of).
quest::Pose head_about_neck(Vec3 neck, float yaw) {
    const quest::Quat q = quest::yaw_quat(yaw);
    return quest::Pose{neck - quest::rotate(q, Vec3{0.0f, -0.12f, 0.15f}), q};
}
const Vec3 kNeck{0.0f, 1.48f, 0.15f};  // kStillHead's neck

// smoothstep from a to b between t0 and t0 + len (peak speed 1.5 * distance / len)
Vec3 ease(Vec3 a, Vec3 b, double t, double t0, double len) {
    double u = (t - t0) / len;
    u = u < 0 ? 0 : u > 1 ? 1 : u;
    const float s = static_cast<float>(u * u * (3 - 2 * u));
    return a + (b - a) * s;
}

HandPose fist(Vec3 p) { return HandPose{p, 1.0f, 0.0f, false}; }  // the grip alone
HandPose open(Vec3 p) { return HandPose{p, 0.0f, 0.0f, false}; }
HandPose shot(Vec3 p) { return HandPose{p, 0.0f, 1.0f, true}; }   // an open hand, its trigger pulled
const Vec3 kRest{0.22f, 1.0f, 0.0f};  // a hand hanging at the side, still (the head at 1.6 m)
const Vec3 kRestL{-0.22f, 1.0f, 0.0f};

void expect(bool ok, const char* what, const Result& r) {
    std::printf("%s %s (punches %d/%d, thwips %d/%d, counters %d/%d, X frames %d, Y frames %d, B frames %d, "
                "first punch %.3f s, peak %.2f m/s)\n",
                ok ? "PASS" : "FAIL", what, r.punches[0], r.punches[1], r.thwips[0], r.thwips[1], r.counters[0],
                r.counters[1], r.x_frames, r.y_frames, r.b_frames, r.first_punch_at, r.peak);
    if (!ok) g_failed++;
}

}  // namespace

int main(int argc, char** argv) {
    double clock = 10.0;
    MotionSettings s;  // the defaults: punch speed 2.0 m/s, the palm counter on
    s.swing_style = argc > 1 && argv[1][0] == '1' ? 1 : 0;  // 0.6.4: every case in both swing styles (test_motion.py)
    std::printf("swing style: %s\n", s.swing_style == 0 ? "Physics" : "The game's own");
    // Each case starts from a still pose held 0.5 s (the hands armed).
    auto still = [](double, int h) { return fist(h == 0 ? kRestL : kRest); };
    {
        Motion m;
        m.configure(s);
        run(m, 36, still, false, clock);
        const Vec3 a{0.15f, 1.45f, -0.15f}, b{0.15f, 1.45f, -0.65f};
        Result r = run(m, 72, [&](double t, int h) {
            return h == 1 ? fist(ease(a, b, t, 0.1, 0.14)) : fist(kRestL);
        }, false, clock);
        expect(r.punches[1] == 1 && r.punches[0] == 0 && r.x_frames >= 5 && r.x_frames <= 8 &&
                   r.first_punch_at > 0.1 && r.first_punch_at < 0.1 + 0.14 + 0.13,
               "a jab: one punch, X pressed as the fist stops", r);
        // pulled back fast: never a punch
        Result back = run(m, 72, [&](double t, int h) {
            return h == 1 ? fist(ease(b, a, t, 0.1, 0.12)) : fist(kRestL);
        }, false, clock);
        expect(back.punches[1] == 0 && back.x_frames == 0, "the fist pulled back fast: no punch", back);
    }
    {
        Motion m;
        m.configure(s);
        run(m, 36, still, false, clock);
        Result r = run(m, 100, [&](double t, int h) {
            return h == 1 ? fist(ease(Vec3{0.15f, 1.45f, -0.15f}, Vec3{0.15f, 1.45f, -0.65f}, t, 0.1, 0.6))
                          : fist(kRestL);
        }, false, clock);
        expect(r.punches[1] == 0, "a slow push of the fist (1.25 m/s): no punch", r);
    }
    {
        Motion m;
        m.configure(s);
        run(m, 36, still, false, clock);
        Result r = run(m, 72, [&](double t, int h) {
            return h == 1 ? fist(ease(Vec3{0.15f, 1.45f, -0.3f}, Vec3{0.15f, 1.45f, -0.38f}, t, 0.1, 0.05))
                          : fist(kRestL);
        }, false, clock);
        expect(r.punches[1] == 0, "a twitch (8 cm, fast): no punch (under 15 cm of stroke)", r);
    }
    {
        Motion m;
        m.configure(s);
        run(m, 36, still, false, clock);
        // a hook: from the right side round to the front
        Result r = run(m, 72, [&](double t, int h) {
            if (h == 0) return fist(kRestL);
            const double u = std::clamp((t - 0.1) / 0.18, 0.0, 1.0);
            const double e = u * u * (3 - 2 * u);
            const double ang = 0.2 + e * 1.2;  // radians round the neck, from the right side towards the front
            return fist(Vec3{static_cast<float>(0.45 * std::cos(ang)), 1.45f,
                             static_cast<float>(0.15 - 0.45 * std::sin(ang) - 0.1)});
        }, false, clock);
        expect(r.punches[1] == 1, "a hook: one punch", r);
    }
    {
        Motion m;
        m.configure(s);
        run(m, 36, still, false, clock);
        Result r = run(m, 72, [&](double t, int h) {
            return h == 1 ? fist(ease(Vec3{0.15f, 1.05f, -0.30f}, Vec3{0.12f, 1.55f, -0.42f}, t, 0.1, 0.15))
                          : fist(kRestL);
        }, false, clock);
        expect(r.punches[1] == 1, "an uppercut: one punch", r);
    }
    {
        // the palm push: Y in a fight, nothing outside one
        for (int fight = 1; fight >= 0; fight--) {
            Motion m;
            m.configure(s);
            run(m, 36, [](double, int h) { return open(h == 0 ? kRestL : kRest); }, fight != 0, clock);
            Result r = run(m, 72, [&](double t, int h) {
                return h == 1 ? open(ease(Vec3{0.15f, 1.4f, -0.2f}, Vec3{0.15f, 1.45f, -0.62f}, t, 0.1, 0.15))
                              : open(kRestL);
            }, fight != 0, clock);
            if (fight) expect(r.counters[1] == 1 && r.y_frames >= 5 && r.punches[1] == 0, "a palm push in a fight: Y", r);
            else expect(r.counters[1] == 0 && r.y_frames == 0, "a palm push outside a fight: nothing", r);
        }
    }
    {
        // the web shot: in a fight an open hand's trigger is B for as long as it is held, along the hand, never a swing
        Motion m;
        m.configure(s);
        g_tweak = [](MotionInput& in) { in.fighting = true; };
        auto held = [](double t, int h) { return h == 1 && t > 0.1 ? shot(Vec3{0.15f, 1.4f, -0.4f}) : open(kRestL); };
        run(m, 36, [](double, int h) { return open(h == 0 ? kRestL : kRest); }, true, clock);
        Result r = run(m, 36, held, true, clock);
        expect(r.thwips[1] == 1 && r.b_frames >= 26 && r.b_frames <= 30 && r.r2_frames == 0 && r.x_frames == 0 &&
                   r.y_frames == 0 && r.aim_frames[1][kAimWeb] > 20 && r.last_aim[1].dir.z < -0.95f,
               "a fight, an open hand's trigger held: B held along the hand, no swing", r);
        // the fight ends with the trigger still held: no jump or swing until it is let go and pulled afresh
        g_tweak = nullptr;
        Result end = run(m, 36, [](double, int h) { return h == 1 ? shot(Vec3{0.15f, 1.4f, -0.4f}) : open(kRestL); },
                         false, clock);
        expect(end.r2_frames == 0 && end.b_frames == 0, "... the fight over, the trigger still held: nothing", end);
        run(m, 10, [](double, int h) { return open(h == 0 ? kRestL : kRest); }, false, clock);
        Result sw = run(m, 36, [](double, int h) { return h == 1 ? shot(Vec3{0.15f, 1.4f, -0.4f}) : open(kRestL); },
                        false, clock);
        // (0.6.4: the swing style: the game's own jumps and swings on R2 at once; Physics shoots a web and no R2)
        expect((s.swing_style == 1 ? sw.r2_frames == 36 && sw.shots[1] == 0 : sw.r2_frames == 0 && sw.shots[1] == 1) &&
                   sw.b_frames == 0 && sw.thwips[1] == 0,
               "... pulled afresh outside a fight: the swing",
               sw);
        // in a fight a fist's trigger is nothing: no web, no swing
        Motion m2;
        m2.configure(s);
        g_tweak = [](MotionInput& in) { in.fighting = true; };
        Result f = run(m2, 72, [](double t, int h) {
            return HandPose{h == 0 ? kRestL : kRest, 1.0f, t > 0.2 ? 1.0f : 0.0f, true};
        }, true, clock);
        g_tweak = nullptr;
        Result o = run(m2, 36, [](double, int h) { return HandPose{h == 0 ? kRestL : kRest, 0.0f, 1.0f, true}; }, false,
                       clock);
        expect(f.b_frames == 0 && f.r2_frames == 0 && f.x_frames == 0 && o.r2_frames == 0,
               "a fist's trigger: nothing, not even when the hand opens with it held", f);
    }
    {
        // 0.6.4: in a fight the web shot comes however slowly the trigger is pulled (up to 0.6.3 a pull with one frame
        // between 0.30 and 0.55 was spent there and shot nothing), once a pull
        for (const double ms : {0.0, 40.0, 80.0, 150.0, 400.0, 900.0}) {
            Motion m;
            m.configure(s);
            g_tweak = [](MotionInput& in) { in.fighting = true; };
            run(m, 36, [](double, int h) { return open(h == 0 ? kRestL : kRest); }, true, clock);
            Result r = run(m, 100, [&](double t, int h) {
                if (h == 0) return open(kRestL);
                const double k = ms > 0 ? (t - 0.1) * 1000.0 / ms : (t > 0.1 ? 1.0 : 0.0);
                return HandPose{Vec3{0.15f, 1.4f, -0.4f}, 0.0f, static_cast<float>(std::min(1.0, std::max(0.0, k))), true};
            }, true, clock);
            expect(r.thwips[1] == 1 && r.b_frames > 10 && r.r2_frames == 0 && r.shots[1] == 0,
                   "a fight, a trigger pulled slowly: one web shot", r);
            g_tweak = nullptr;
        }
        // a trigger resting half pulled as the fight ends, then pulled on: no swing and no web until it is let go
        Motion m;
        m.configure(s);
        const auto half = [](double, int h) {
            return h == 1 ? HandPose{Vec3{0.15f, 1.4f, -0.4f}, 0.0f, 0.45f, true} : open(kRestL);
        };
        g_tweak = [](MotionInput& in) { in.fighting = true; };
        run(m, 36, half, true, clock);
        g_tweak = nullptr;
        run(m, 10, half, false, clock);
        Result r = run(m, 36, [](double, int h) { return h == 1 ? shot(Vec3{0.15f, 1.4f, -0.4f}) : open(kRestL); }, false,
                       clock);
        expect(r.r2_frames == 0 && r.shots[1] == 0 && r.b_frames == 0,
               "a trigger half pulled as the fight ends, pulled on after it: nothing", r);
    }
    {
        // the web hand: a trigger pulled with the hand open holds the swing; closing the hand and waving it is no punch
        Motion m;
        m.configure(s);
        run(m, 36, [](double, int h) { return open(h == 0 ? kRestL : kRest); }, false, clock);
        run(m, 10, [](double, int h) {
            return h == 1 ? HandPose{kRest, 0.0f, 1.0f, true} : open(kRestL);
        }, false, clock);
        Result r = run(m, 72, [&](double t, int h) {
            if (h == 0) return open(kRestL);
            return HandPose{ease(Vec3{0.15f, 1.45f, -0.15f}, Vec3{0.15f, 1.45f, -0.65f}, t, 0.1, 0.14), 1.0f, 1.0f, true};
        }, false, clock);
        expect(r.punches[1] == 0, "the hand holding a swing, closed and thrown: no punch", r);
    }
    {
        // both hands alternating jabs every 0.2 s for 2 s: each lands; never two from one hand within 0.25 s
        Motion m;
        m.configure(s);
        run(m, 36, still, false, clock);
        Result r = run(m, 144, [&](double t, int h) {
            const double period = 0.4, offset = h == 0 ? 0.0 : 0.2;
            const double ph = std::fmod(t + 10 - offset, period);
            const Vec3 a = h == 0 ? Vec3{-0.15f, 1.45f, -0.15f} : Vec3{0.15f, 1.45f, -0.15f};
            const Vec3 b = h == 0 ? Vec3{-0.15f, 1.45f, -0.6f} : Vec3{0.15f, 1.45f, -0.6f};
            return fist(ph < 0.13 ? ease(a, b, ph, 0.0, 0.13) : ease(b, a, ph, 0.18, 0.2));
        }, false, clock);
        expect(r.punches[0] >= 4 && r.punches[1] >= 4 && r.punches[0] <= 6 && r.punches[1] <= 6,
               "both hands jabbing in turn (2.5 a second each): every one lands", r);
    }
    // ---- 0.6.3: the grip alone is the fist whatever the finger does, at the frame rates the headset really has
    for (int fps : {72, 36, 30, 24}) {
        kDt = 1.0f / static_cast<float>(fps);
        for (int finger = 0; finger < 3; finger++) {  // off the trigger, resting on it, pulling it
            Motion m;
            m.configure(s);
            auto g = [&](Vec3 p) { return HandPose{p, 0.6f, finger == 2 ? 1.0f : 0.0f, finger > 0}; };
            run(m, fps / 2, [&](double, int h) { return g(h == 0 ? kRestL : kRest); }, false, clock);
            const Vec3 a{0.15f, 1.45f, -0.15f}, b{0.15f, 1.45f, -0.65f};
            Result r = run(m, fps, [&](double t, int h) { return g(h == 1 ? ease(a, b, t, 0.1, 0.14) : kRestL); }, false,
                           clock);
            char what[128];
            std::snprintf(what, sizeof what, "%d frames a second, the grip alone, the finger %s: a jab is one X, nothing else",
                          fps, finger == 0 ? "off the trigger" : finger == 1 ? "on it" : "pulling it");
            expect(r.punches[1] == 1 && r.x_presses == 1 && r.b_frames == 0 && r.y_frames == 0 && r.r2_frames == 0 &&
                       r.l2_frames == 0, what, r);
        }
        // a hard blow (peak 7 m/s: 19 cm between two frames at 36 a second) is a blow, not a lost controller
        Motion m;
        m.configure(s);
        run(m, fps / 2, still, false, clock);
        Result hard = run(m, fps, [&](double t, int h) {
            return h == 1 ? fist(ease(Vec3{0.18f, 1.4f, 0.0f}, Vec3{0.1f, 1.45f, -0.7f}, t, 0.1, 0.15)) : fist(kRestL);
        }, false, clock);
        expect(hard.punches[1] == 1 && hard.x_presses == 1, "... a hard blow (7 m/s) lands", hard);
        // both hands in turn, as fast as anyone: every blow a press of its own
        Motion m2;
        m2.configure(s);
        run(m2, fps / 2, still, false, clock);
        Result fast = run(m2, fps * 2, [&](double t, int h) {
            const double period = 0.4, offset = h == 0 ? 0.0 : 0.2;
            const double ph = std::fmod(t + 10 - offset, period);
            const Vec3 a = h == 0 ? Vec3{-0.15f, 1.45f, -0.15f} : Vec3{0.15f, 1.45f, -0.15f};
            const Vec3 b = h == 0 ? Vec3{-0.15f, 1.45f, -0.6f} : Vec3{0.15f, 1.45f, -0.6f};
            return fist(ph < 0.13 ? ease(a, b, ph, 0.0, 0.13) : ease(b, a, ph, 0.18, 0.2));
        }, false, clock);
        expect(fast.punches[0] >= 4 && fast.punches[1] >= 4 && fast.x_presses >= fast.punches[0] + fast.punches[1] - 1 &&
                   fast.x_presses <= fast.punches[0] + fast.punches[1],
               "... both hands in turn: every blow is its own press of X", fast);
        std::printf("     %d blows, %d presses\n", fast.punches[0] + fast.punches[1], fast.x_presses);
    }
    kDt = 1.0f / 72.0f;
    {
        // nothing by accident: a guard raised, arms dropped, walking arms, both fists thrown about: never the items (L2)
        struct Case {
            const char* what;
            Vec3 a, b;
            double len;
        };
        const Case cases[] = {
            {"both fists raised to guard", {0.2f, 1.0f, -0.1f}, {0.12f, 1.45f, -0.02f}, 0.25},
            {"both arms dropped to the sides", {0.15f, 1.45f, -0.05f}, {0.25f, 0.95f, 0.1f}, 0.25},
            {"arms swinging as in a walk", {0.25f, 0.95f, 0.15f}, {0.25f, 0.95f, -0.2f}, 0.4},
        };
        for (const Case& k : cases) {
            Motion m;
            m.configure(s);
            run(m, 36, [&](double, int h) { return fist(Vec3{h == 0 ? -k.a.x : k.a.x, k.a.y, k.a.z}); }, true, clock);
            Result r = run(m, 72, [&](double t, int h) {
                Vec3 p = ease(k.a, k.b, t, 0.1, k.len);
                if (h == 0) p.x = -p.x;
                return fist(p);
            }, true, clock);
            expect(r.x_frames == 0 && r.y_frames == 0 && r.b_frames == 0 && r.l2_frames == 0, k.what, r);
        }
        Motion m;
        m.configure(s);
        run(m, 36, [](double, int h) { return fist(Vec3{h == 0 ? -0.2f : 0.2f, 1.5f, -0.35f}); }, true, clock);
        Result slam = run(m, 72, [](double t, int h) {
            return fist(ease(Vec3{h == 0 ? -0.2f : 0.2f, 1.5f, -0.35f}, Vec3{h == 0 ? -0.2f : 0.2f, 1.0f, -0.35f}, t, 0.1,
                             0.15));
        }, true, clock);
        expect(slam.l2_frames == 0 && slam.y_frames == 0 && slam.b_frames == 0 && slam.x_presses >= 1,
               "both fists slammed down: the attack, never the items (L2)", slam);
    }
    {
        // nothing while he swings, is on a wall or flies outside a fight, nor just after
        const char* names[] = {"swinging (the game's word)", "on a wall", "in the air, no fight", "the other hand's swing"};
        for (int k = 0; k < 4; k++) {
            Motion m;
            m.configure(s);
            run(m, 36, [](double, int h) { return open(h == 0 ? kRestL : kRest); }, false, clock);
            g_tweak = [k](MotionInput& in) {
                in.swinging = k == 0;
                in.on_wall = k == 1;
                in.in_air = k == 2;
            };
            Result r = run(m, 144, [&](double t, int h) {
                const Vec3 a{0.15f, 1.45f, -0.15f}, b{0.15f, 1.45f, -0.65f};
                if (h == 0) return k == 3 ? shot(Vec3{-0.2f, 1.7f, -0.3f}) : open(ease(kRestL, Vec3{-0.2f, 1.5f, -0.6f}, t, 0.9, 0.15));
                return fist(t < 0.5 ? ease(a, b, t, 0.1, 0.14) : ease(b, a, t, 0.6, 0.14));
            }, k == 0, clock, [&](double t) {
                return quest::Pose{ease(Vec3{0, 1.6f, 0}, Vec3{0.25f, 1.6f, 0}, t, 1.4, 0.15), quest::Quat{0, 0, 0, 1}};
            });
            g_tweak = nullptr;
            expect(r.x_frames == 0 && r.y_frames == 0 && r.b_frames == 0 && r.l2_frames == 0, names[k], r);
            // landed: after a moment a blow counts again
            run(m, 36, still, false, clock);
            Result land = run(m, 72, [&](double t, int h) {
                return h == 1 ? fist(ease(Vec3{0.15f, 1.45f, -0.15f}, Vec3{0.15f, 1.45f, -0.65f}, t, 0.1, 0.14))
                              : fist(kRestL);
            }, false, clock);
            expect(land.x_presses == 1, "... and once down, a blow counts again", land);
        }
    }
    {
        // 0.6.4 flips (the owner: hold A, then a stick movement flips that way; side flips and a twirl too): in the air,
        // A held, a flick 0.25 s later picks the kind; no flick: a front flip at 0.45 s; on the ground A is the jump
        struct FlipCase {
            const char* what;
            float x, y;
            bool air;
            int want;  // the kind, 0 none
        };
        const FlipCase cases[] = {
            {"forward: a front flip", 0.0f, 1.0f, true, 1},     {"back: a back flip", 0.0f, -1.0f, true, 2},
            {"left: a side flip left", -1.0f, 0.0f, true, 3},  {"right: a side flip right", 1.0f, 0.0f, true, 4},
            {"forward-left: a twirl left", -0.7f, 0.7f, true, 5}, {"back-right: a twirl right", 0.7f, -0.7f, true, 6},
            {"no flick: a front flip", 0.0f, 0.0f, true, 1},   {"on the ground: no flip (A jumps)", 1.0f, 0.0f, false, 0},
        };
        for (const FlipCase& k : cases) {
            Motion m;
            m.configure(s);
            run(m, 10, still, false, clock);
            g_tweak = [&k](MotionInput& in) { in.in_air = k.air; };
            g_a_button = true;
            Result before = run(m, 9, still, false, clock);  // 0.125 s held, the stick still at the centre
            g_stick_x = k.x;
            g_stick_y = k.y;
            Result after = run(m, 27, still, false, clock);
            g_a_button = false;
            g_stick_x = g_stick_y = 0;
            g_tweak = nullptr;
            int got = 0, total = 0;
            for (int i = 1; i < 8; i++) {
                total += before.flips[i] + after.flips[i];
                if (before.flips[i] + after.flips[i] > 0) got = i;
            }
            const bool ok = k.want == 0 ? total == 0 && after.r2_frames > 0 : total == 1 && got == k.want;
            std::printf("%s flip: %s (got kind %d, %d flips)\n", ok ? "PASS" : "FAIL", k.what, got, total);
            if (!ok) g_failed++;
        }
        // chaining: A still held, the stick back at the centre and the flip done, a second flick flips again
        Motion m;
        m.configure(s);
        run(m, 10, still, false, clock);
        g_tweak = [](MotionInput& in) { in.in_air = true; };
        g_a_button = true;
        run(m, 9, still, false, clock);
        g_stick_x = 1.0f;
        Result a = run(m, 6, still, false, clock);
        g_stick_x = 0.0f;
        Result b = run(m, 72, still, false, clock);  // 1 s back at the centre (72 frames a second)
        g_stick_x = -1.0f;
        Result c = run(m, 6, still, false, clock);
        g_a_button = false;
        g_stick_x = 0;
        g_tweak = nullptr;
        const bool ok = a.flips[4] == 1 && b.flips[1] == 0 && c.flips[3] == 1;
        std::printf("%s flip: chained, right then left with A held (got %d, %d, %d)\n", ok ? "PASS" : "FAIL", a.flips[4],
                    b.flips[1], c.flips[3]);
        if (!ok) g_failed++;
    }
    {
        // the sticks' clicks: both (recentring, one 60 ms before the other) reach the game as nothing; one alone, held
        Motion m;
        m.configure(s);
        run(m, 10, still, false, clock);
        g_right_click = true;
        Result a = run(m, 4, still, false, clock);
        g_left_click = true;
        g_tweak = [](MotionInput& in) { in.chord = true; };
        Result b = run(m, 30, still, false, clock);
        g_tweak = nullptr;
        g_left_click = false;
        Result c = run(m, 30, still, false, clock);
        g_right_click = false;
        run(m, 5, still, false, clock);
        g_left_click = true;
        Result d = run(m, 36, still, false, clock);
        g_left_click = false;
        expect(a.r1_frames + b.r1_frames + c.r1_frames + a.l2_frames + b.l2_frames + c.l2_frames == 0 && d.l2_frames >= 18 &&
                   d.l2_frames <= 23, "both sticks clicked: nothing for the game; one held alone: its button", d);
    }
    // ---- 0.6.0: the hands' lines for the game's target pick (game_events.cpp's SelectTarget hook)
    auto aim_line = [](const char* what, const AimLine& a) {
        std::printf("     %s: kind %d, origin (%.2f %.2f %.2f), dir (%.2f %.2f %.2f)\n", what, a.kind, a.origin.x,
                    a.origin.y, a.origin.z, a.dir.x, a.dir.y, a.dir.z);
    };
    {
        // a jab: a punch line BEFORE X (the game takes its target as the attack begins), from the neck, straight ahead
        Motion m;
        m.configure(s);
        run(m, 36, still, false, clock);
        const Vec3 a{0.15f, 1.45f, -0.15f}, b{0.15f, 1.45f, -0.65f};
        Result r = run(m, 72, [&](double t, int h) {
            return h == 1 ? fist(ease(a, b, t, 0.1, 0.14)) : fist(kRestL);
        }, false, clock);
        const AimLine& l = r.last_aim[1];
        const bool ok = r.punches[1] == 1 && r.punch_aim_before_x[1] >= 2 && l.kind == kAimPunch &&
                        quest::length(l.origin - kNeck) < 0.01f && l.dir.z < -0.85f && std::fabs(l.dir.y) < 0.3f &&
                        r.aim_frames[0][kAimPunch] == 0;
        expect(ok, "a jab's line: there before X, from the neck, straight ahead, the other hand none", r);
        aim_line("the jab's line", l);
        std::printf("     punch-line frames before X: %d, in all %d\n", r.punch_aim_before_x[1], r.aim_frames[1][1]);
        // pulled back: no line
        Result back = run(m, 72, [&](double t, int h) {
            return h == 1 ? fist(ease(b, a, t, 0.1, 0.12)) : fist(kRestL);
        }, false, clock);
        expect(back.aim_frames[1][kAimPunch] == 0, "the fist pulled back: no punch line", back);
    }
    {
        // a hook from the right side round to the front: its line ahead and across to the left (the way it swings)
        Motion m;
        m.configure(s);
        run(m, 36, still, false, clock);
        float min_x = 1;
        int lines = 0;
        AimLine last;
        for (int f = 0; f < 72; f++) {
            const double t = f * kDt;
            Result r = run(m, 1, [&](double, int h) {
                if (h == 0) return fist(kRestL);
                const double u = std::clamp((t - 0.1) / 0.18, 0.0, 1.0);
                const double e = u * u * (3 - 2 * u);
                const double ang = 0.2 + e * 1.2;
                return fist(Vec3{static_cast<float>(0.45 * std::cos(ang)), 1.45f,
                                 static_cast<float>(0.15 - 0.45 * std::sin(ang) - 0.1)});
            }, false, clock);
            if (r.last_aim[1].kind == kAimPunch) {
                lines++;
                last = r.last_aim[1];
                min_x = std::min(min_x, r.last_aim[1].dir.x);
            }
        }
        const bool ok = lines >= 3 && last.dir.z < -0.4f && min_x < 0.6f;
        std::printf("%s a hook's line: ahead, swinging across (frames %d, least x %.2f)\n", ok ? "PASS" : "FAIL", lines,
                    min_x);
        aim_line("the hook's last line", last);
        if (!ok) g_failed++;
    }
    {
        // the B button: the right hand's line while it is held and 0.4 s after; none when it points at the floor
        Motion m;
        m.configure(s);
        run(m, 36, [](double, int h) { return open(h == 0 ? kRestL : kRest); }, false, clock);
        g_b_button = true;
        Result held = run(m, 10, [](double, int h) { return open(h == 0 ? kRestL : kRest); }, false, clock);
        g_b_button = false;
        Result after = run(m, 72, [](double, int h) { return open(h == 0 ? kRestL : kRest); }, false, clock);
        const int frames = held.aim_frames[1][kAimWeb] + after.aim_frames[1][kAimWeb];
        const bool ok = held.aim_frames[1][kAimWeb] == 10 && frames >= 36 && frames <= 42 && held.b_frames == 10 &&
                        held.aim_frames[0][kAimWeb] == 0 && held.last_aim[1].dir.z < -0.95f;
        std::printf("%s the B button: the right hand's web line, held and 0.4 s after (frames %d of 10 + 72)\n",
                    ok ? "PASS" : "FAIL", frames);
        if (!ok) g_failed++;
        Motion m2;
        m2.configure(s);
        const float a80 = -80.0f * quest::kPi / 180.0f;
        const quest::Quat floor{std::sin(a80 / 2), 0, 0, std::cos(a80 / 2)};
        auto at_floor = [&](double, int h) {
            HandPose p = open(h == 0 ? kRestL : kRest);
            p.aim = floor;
            return p;
        };
        run(m2, 36, at_floor, false, clock);
        g_b_button = true;
        Result f = run(m2, 10, at_floor, false, clock);
        g_b_button = false;
        expect(f.aim_frames[1][kAimWeb] == 0 && f.b_frames == 10, "the B button, the hand pointing at the floor: B, no line",
               f);
    }
    // ---- the dodge: the body leaning, never the head turning
    {
        Motion m;
        m.configure(s);
        run(m, 36, still, false, clock);
        auto leaning = [&](double t) {
            return quest::Pose{ease(Vec3{0, 1.6f, 0}, Vec3{0.25f, 1.6f, 0}, t, 0.1, 0.15), quest::Quat{0, 0, 0, 1}};
        };
        Result calm = run(m, 72, still, false, clock, leaning);
        expect(calm.dodges == 0 && calm.y_frames == 0, "a quick lean outside a fight: nothing", calm);
        run(m, 36, still, true, clock);
        Result lean = run(m, 72, still, true, clock, leaning);
        expect(lean.dodges == 1 && lean.y_frames >= 5, "a quick lean to the side: a dodge (Y)", lean);
        Motion m2;
        m2.configure(s);
        run(m2, 72, still, false, clock, [&](double) { return head_about_neck(kNeck, 0.0f); });
        Result turn = run(m2, 72, still, true, clock, [&](double t) {
            const double u = std::clamp((t - 0.1) / 0.15, 0.0, 1.0);
            return head_about_neck(kNeck, static_cast<float>(1.4 * u * u * (3 - 2 * u)));
        });
        expect(turn.dodges == 0 && turn.y_frames == 0, "a quick look round (the neck still): no dodge", turn);
    }
    // ---- pick_along_line: the game's world (units, z up), he looks along -y from (0, 0, 150)
    {
        const float o[3] = {0, 0, 150}, d[3] = {0, -1, 0};
        struct Case {
            const char* what;
            std::vector<std::array<float, 3>> pts;
            float cone, max;
            int want;
        };
        const Case cases[] = {
            {"the one on the line, not the one 37 degrees off", {{300, -400, 100}, {0, -400, 100}}, 0.45f, 1000, 1},
            {"one 37 degrees off alone: none (cone 0.45 rad)", {{300, -400, 100}}, 0.45f, 1000, -1},
            {"behind: none", {{0, 400, 100}}, 0.45f, 1000, -1},
            {"past the farthest: none", {{0, -1200, 100}}, 0.45f, 1000, -1},
            {"1.5 m lower at 3 m: still picked (up and down count half)", {{0, -300, 0}}, 0.30f, 3000, 0},
            {"the near one just off the line before the far one on it", {{0, -900, 100}, {40, -200, 100}}, 0.45f, 1000,
             1},
            {"none at all: none", {}, 0.45f, 1000, -1},
        };
        for (const Case& c : cases) {
            float pts[8][3];
            for (size_t i = 0; i < c.pts.size(); i++) {
                for (int k = 0; k < 3; k++) pts[i][k] = c.pts[i][k];
            }
            const int got = pick_along_line(o, d, pts, static_cast<int>(c.pts.size()), c.cone, c.max, 45.0f);
            const bool ok = got == c.want;
            std::printf("%s pick_along_line: %s (got %d, want %d)\n", ok ? "PASS" : "FAIL", c.what, got, c.want);
            if (!ok) g_failed++;
        }
    }
    {
        // 0.6.4 Physics swinging: a trigger shoots a web and never jumps; a pull on one that holds swings
        MotionSettings ps;
        ps.swing_style = 0;
        const auto yes = [&](bool ok, const char* what, const Result& r) {
            std::printf("%s %s (shots %d/%d, pulls %d/%d, let go %d/%d, R2 %d frames from %.2f to %.2f s, punches %d/%d)\n",
                        ok ? "PASS" : "FAIL", what, r.shots[0], r.shots[1], r.pulled[0], r.pulled[1], r.let_go[0],
                        r.let_go[1], r.r2_frames, r.r2_first, r.r2_last, r.punches[0], r.punches[1]);
            if (!ok) g_failed++;
        };
        const Vec3 reach{0.25f, 1.5f, -0.55f}, body{0.22f, 1.2f, -0.2f};
        const Vec3 way = Vec3{0, 0.6f, -0.8f};
        const auto held = [&](bool on) {
            return [=](MotionInput& in) {
                in.web_held[0] = in.web_held[1] = on;
                in.web_dir[0] = in.web_dir[1] = way;
            };
        };
        double clk = 100;
        {
            Motion m;
            m.configure(ps);
            run(m, 20, [&](double, int h) { return open(h == 1 ? reach : kRestL); }, false, clk);
            g_tweak = held(false);
            Result r = run(m, 72, [&](double, int h) { return h == 1 ? shot(reach) : open(kRestL); }, false, clk);
            yes(r.shots[1] == 1 && r.shots[0] == 0 && r.r2_frames == 0 && r.b_frames == 0 && r.pulled[1] == 0,
                "a trigger held: one web, no jump, no swing", r);
            g_tweak = held(true);  // it caught: still nothing until the hand pulls
            r = run(m, 72, [&](double, int h) { return h == 1 ? shot(reach) : open(kRestL); }, false, clk);
            yes(r.r2_frames == 0 && r.pulled[1] == 0, "it holds, the hand still: no swing", r);
            r = run(m, 72, [&](double t, int h) {
                return h == 1 ? HandPose{ease(reach, body, t, 0.2, 0.25), 0.0f, 1.0f, true} : open(kRestL);
            }, false, clk);
            yes(r.pulled[1] == 1 && r.r2_first >= 0.2 && r.r2_first < 0.42 && r.r2_last > 0.97 && r.punches[1] == 0 &&
                    r.let_go[1] == 0,
                "the hand pulled in: the swing, from the pull on", r);
            r = run(m, 36, [&](double, int h) { return h == 1 ? open(body) : open(kRestL); }, false, clk);
            yes(r.let_go[1] == 1 && r.r2_frames == 0, "the trigger let go: off the web at once", r);
        }
        {
            Motion m;  // pulled before it holds: nothing; a web that fell away: nothing
            m.configure(ps);
            run(m, 20, [&](double, int h) { return open(h == 1 ? reach : kRestL); }, false, clk);
            g_tweak = held(false);
            Result r = run(m, 72, [&](double t, int h) {
                return h == 1 ? HandPose{ease(reach, body, t, 0.2, 0.25), 0.0f, 1.0f, true} : open(kRestL);
            }, false, clk);
            yes(r.shots[1] == 1 && r.pulled[1] == 0 && r.r2_frames == 0, "a pull on a web that does not hold: nothing", r);
        }
        {
            Motion m;  // the other hand's web takes the swing over
            m.configure(ps);
            g_tweak = held(true);
            run(m, 20, [&](double, int h) { return open(h == 1 ? reach : kRestL); }, false, clk);
            run(m, 40, [&](double t, int h) {
                return h == 1 ? HandPose{ease(reach, body, t, 0.2, 0.25), 0.0f, 1.0f, true} : open(kRestL);
            }, false, clk);
            const Vec3 reachL{-0.25f, 1.5f, -0.55f}, bodyL{-0.22f, 1.2f, -0.2f};
            Result r = run(m, 90, [&](double t, int h) {
                return h == 1 ? shot(body) : HandPose{ease(reachL, bodyL, t, 0.4, 0.25), 0.0f, t > 0.1 ? 1.0f : 0.0f, true};
            }, false, clk);
            yes(r.shots[0] == 1 && r.pulled[0] == 1 && r.let_go[1] == 0 && r.r2_frames == 90,
                "the other hand's web, pulled: both bear him, the swing goes on", r);
            r = run(m, 40, [&](double, int h) { return h == 1 ? open(body) : shot(bodyL); }, false, clk);
            yes(r.let_go[1] == 1 && r.let_go[0] == 0 && r.r2_frames == 40, "the first let go: the swing goes on on the other", r);
        }
        {
            Motion m;  // in the air a web bears him as it holds, no pull; down on his feet it is only in his hand
            m.configure(ps);
            g_tweak = {};
            run(m, 20, [&](double, int h) { return open(h == 1 ? reach : kRestL); }, false, clk);
            int n = 0;
            g_tweak = [&](MotionInput& in) {
                in.in_air = true;
                in.web_held[1] = n++ >= 10;
                in.web_dir[1] = Vec3{0, 0.6f, -0.8f};
            };
            Result r = run(m, 60, [&](double, int h) { return h == 1 ? shot(reach) : open(kRestL); }, false, clk);
            yes(r.shots[1] == 1 && r.pulled[1] == 1 && r.r2_frames >= 48 && r.r2_frames <= 51, "in the air: it holds, he swings", r);
            n = 0;
            g_tweak = [&](MotionInput& in) {
                in.in_air = n < 5;
                in.web_held[1] = true;
                in.web_down[1] = n++ == 0;
                in.web_dir[1] = Vec3{0, 0.6f, -0.8f};
            };
            r = run(m, 60, [&](double, int h) { return h == 1 ? shot(reach) : open(kRestL); }, false, clk);
            yes(r.let_go[1] == 0 && r.pulled[1] == 0 && r.r2_frames == 0, "he stands again: the web in his hand, no jump", r);
        }
        {
            Motion m;  // a web held by the other hand's grip alone
            m.configure(ps);
            g_tweak = [](MotionInput& in) { in.web_grip_hand = 0; };
            Result r = run(m, 40, [&](double, int h) {
                return h == 1 ? open(kRest) : HandPose{kRestL, 1.0f, 0.0f, true};
            }, false, clk);
            yes(r.r2_frames == 40 && r.punches[0] == 0, "held by a grip: the swing goes on", r);
            g_tweak = {};
            r = run(m, 20, [&](double, int h) { return open(h == 1 ? kRest : kRestL); }, false, clk);
            yes(r.r2_frames == 0, "... and ends with it", r);
        }
        {
            Motion m;  // the lead lets the web go (the swing over): R2 up, and the trigger still held shoots nothing
            m.configure(ps);
            g_tweak = held(true);
            run(m, 20, [&](double, int h) { return open(h == 1 ? reach : kRestL); }, false, clk);
            run(m, 60, [&](double t, int h) {
                return h == 1 ? HandPose{ease(reach, body, t, 0.2, 0.25), 0.0f, 1.0f, true} : open(kRestL);
            }, false, clk);
            int n = 0;
            g_tweak = [&](MotionInput& in) { in.web_cut[1] = n++ == 0; };
            Result r = run(m, 60, [&](double, int h) { return h == 1 ? shot(body) : open(kRestL); }, false, clk);
            yes(r.let_go[1] == 1 && r.r2_frames == 0 && r.shots[1] == 0, "the swing over: R2 up, no new web by itself", r);
        }
        {
            Motion m;  // in the game's combat states the trigger is the web shot (B), as ever
            m.configure(ps);
            g_tweak = [](MotionInput& in) { in.fighting = true; };
            run(m, 20, [&](double, int h) { return open(h == 1 ? reach : kRestL); }, true, clk);
            Result r = run(m, 36, [&](double, int h) { return h == 1 ? shot(reach) : open(kRestL); }, true, clk);
            yes(r.shots[1] == 0 && r.b_frames > 30 && r.r2_frames == 0, "in a fight: B, no swing web", r);
        }
        {
            Motion m;  // A: the jump, a press of R2; held on it is not a swing
            m.configure(ps);
            g_tweak = {};
            run(m, 20, [&](double, int h) { return open(h == 1 ? kRest : kRestL); }, false, clk);
            g_a_button = true;
            Result r = run(m, 72, [&](double, int h) { return open(h == 1 ? kRest : kRestL); }, false, clk);
            g_a_button = false;
            yes(r.r2_first == 0 && r.r2_frames >= 18 && r.r2_frames <= 23, "A: a jump, never a swing", r);
            run(m, 10, [&](double, int h) { return open(h == 1 ? kRest : kRestL); }, false, clk);
            MotionSettings own = ps;
            own.swing_style = 1;
            m.configure(own);
            run(m, 10, [&](double, int h) { return open(h == 1 ? kRest : kRestL); }, false, clk);
            g_a_button = true;
            r = run(m, 72, [&](double, int h) { return open(h == 1 ? kRest : kRestL); }, false, clk);
            g_a_button = false;
            yes(r.r2_frames == 72, "The game's own: A held is R2 held, as before", r);
            run(m, 10, [&](double, int h) { return open(h == 1 ? kRest : kRestL); }, false, clk);
            r = run(m, 36, [&](double, int h) { return h == 1 ? shot(reach) : open(kRestL); }, false, clk);
            yes(r.shots[1] == 0 && r.r2_frames == 36, "The game's own: a trigger is R2 at once, as before", r);
        }
        g_tweak = {};
    }
    std::printf(g_failed == 0 ? "motion_test: all cases hold\n" : "motion_test: %d case(s) failed\n", g_failed);
    return g_failed == 0 ? 0 : 1;
}
