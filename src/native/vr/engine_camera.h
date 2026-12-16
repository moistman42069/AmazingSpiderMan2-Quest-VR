// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: first person by the game's own camera (0.5.1). The game draws and culls from Spider-Man's eyes,
// looking where the headset looks, instead of its third-person view being re-projected (0.5.0: everything the game's
// camera did not face was missing, and the picture swung with the game's camera).
//
// The engine (Glitch, an Irrlicht fork; reversed from libtasm2arm32.so):
//  - the camera system's singleton is the global at 0x134f9c8; its engine camera node (CCameraSceneNode, 0x350
//    bytes, vtable 0x130e2e0) at +0x38, made in its base constructor 0x155d58;
//  - the scene manager is at node+0xe8, its active camera at +0x104 (the camera's render 0x7b7d90 checks it);
//  - 0x7b7ae8 builds the camera's matrices from its inputs: its world position (getAbsolutePosition 0x1538a4: the
//    absolute matrix's translation, node+0x40..0x48), its target (+0x10c), its up (+0x118); the projection from
//    Fovy (+0x128, radians), aspect (+0x12c), near (+0x130), far (+0x134) when dirty (+0x340 bit 2); then the
//    view (+0x200), view-projection (+0x280), inverse view (+0x2c0) and the culling frustum (0x7b15fc). Its callers:
//    the render (0x7b7d90), the HUD's markers (0x333e30) and the camera scripts.
// The hook at its entry puts the eyes' place and the headset's view in those inputs on the active main camera; the
// function then builds everything from them, culling included. After the frame's step the game's own inputs go back
// (engine_camera_after_step), so its own camera code goes on from where it was.
//
// 0.6.0, "things de-rendering" (notes/swarm/session16/report_cull.md): the scene draw 0x4f7d98 (r2 0: its culling
// pass) updates the occluders (0x163384) and runs the cullers BEFORE any camera build the hook acts on, with the
// camera where the game's camera system left it (third person, metres behind him). engine_camera_scene_hook builds
// the camera from the eyes at that function's entry: Cpu::call(0x7b7ae8, node) re-enters engine_camera_hook (a
// hooked function has no AOT direct entry: the call runs it in the JIT through the runtime's hook jump). The culler's
// size test past Culler_ClipDistance scales with tan(fovy / 2) (0x50e438: [0x133c438]^2 * tanf(fovy / 2)): in first
// person the float at 0x133c438 is scaled so far things are kept as the game's own camera would keep them.
//
// 0.6.2, cutscenes around him (the owner: "fully immersive, not first person, not a screen"): the same hook owns the
// camera during a cutscene, the eyes' centre at the cutscene camera's place and the view its levelled basis times the
// head's turn (CamPlan.at_game_camera), the field of view the eyes' with the culling margin: the game draws and culls
// where he looks (no black sky outside the cutscene camera's narrow view, 0.6.0's), both eyes exact (tasm2vr.cpp's
// owned path; tools/test_camera.py).
#pragma once

#include <cstdint>

#include "core/host.h"
#include "vr/cutscene.h"

namespace tvr {

// What the hook does this frame (set before the game's step).
struct CamPlan {
    bool own = false;
    float offset[3] = {};   // the eyes' place from the head joint (game units, world axes)
    float forward[3] = {};  // the view's forward (unit, world)
    float up[3] = {};       // the view's up (unit, world)
    float fovy = 0;         // radians
    float aspect = 1;       // width / height
    float near_m = 0.08f;       // first person's near plane in metres (never past the game's own, 10 units, or 12 cm)
    float scale = 100;      // game units a metre
    // 0.6.0 (the view locked to his body): his head joint as the hook reads it, and how much it is steadied:
    // 0 as read (this step's joint), 1 only its vertical bob (the world's up: the run's step) steadied, the rest as
    // read (the default), 2 every axis steadied (0.5.3's, which lags a swing's turns)
    int head_filter = 1;
    float world_up[3] = {0, 0, 1};  // the world's up (unit; the game's is +Z: tasm2vr.cpp's WorldMap.u)
    // the scene's culling pass from the eyes (engine_camera_scene_hook) and its far-size test scaled to the game
    // camera's field of view (0x133c438)
    bool cull_from_eyes = true;
    // 0.6.2 (render): how far past Culler_ClipDistance small things stay, against what the game's own camera keeps
    // (1: as the game's camera; 2: twice as far). The size test keeps a node while half-diagonal^2 > depth *
    // threshold^2 * tan(fovy/2): the threshold is divided by sqrt(far_reach).
    float far_reach = 1;
    // 0.6.2 cutscenes around him (option "cutscenes" 0; tasm2vr.cpp plan_cutscene): the eyes' centre hangs at the game's
    // own camera (a cutscene's camera drives the main camera node, as the chase camera does: report_cutscene.md, session
    // 18), not at his head, and his body is the game's. The head is given in the ROOM's axes (x right, y up, z back,
    // against where he faced as the cutscene began) and the hook maps them with THIS step's camera, so a cut moves the
    // view in the same frame the camera moves: its basis levelled (`level`: its yaw only, the world's up; the head
    // alone pitches and rolls the view) or whole. offset, forward, up and hud are unused then.
    bool at_game_camera = false;
    bool level = true;
    float mirror = 1;                         // the room's right = mirror * (forward x up) in the world (world_map's)
    float room_forward[3] = {0, 0, -1};       // the view's forward and up (unit, room axes)
    float room_up[3] = {0, 1, 0};
    float room_offset[3] = {};                // the eyes' centre from where it was as the cutscene began (metres, room)
    // the HUD panel from the eyes' centre in the room's axes (centre in game units, the rest unit): the hook maps it
    // into `hud` for the markers
    float hud_room_centre[3] = {}, hud_room_right[3] = {}, hud_room_down[3] = {}, hud_room_normal[3] = {};
    // his web's start at the player's hand (first person, while his arm follows it): the palm from the eyes' centre
    // (game units, world axes); [0] his left, [1] his right. The web line's update (engine_camera_web_hook) reads it
    // from his hand joint, which is moved there just before (0.5.1 moved Electro's nodes, never his)
    bool web[2] = {false, false};
    float web_offset[2][3] = {};
    // the HUD panel as it hangs in front of the eyes (last frame's place), in the world from the eyes' centre (game
    // units): the game's world-anchored markers (objective, lock-on, QTE prompts, aim) are put where the line from the
    // eyes to what they mark crosses it (engine_camera_marker_hook)
    struct Hud {
        bool valid = false;
        float centre[3] = {};          // the panel's centre from the eyes
        float right[3] = {}, down[3] = {};  // its axes (unit, world)
        float normal[3] = {};          // away from the eyes (unit)
        float half_w = 0, half_h = 0;  // game units
        int screen_w = 0, screen_h = 0;  // the game's screen (its HUD's pixels)
    } hud;
};

// The game's own camera, as its code left it before the hook (the last frame it was seen).
struct GameCam {
    bool valid = false;
    float pos[3] = {}, target[3] = {}, up[3] = {};
    float fovy = 0, aspect = 0;
    long frame = -1;
};

// What the hook put in the camera this frame.
struct OwnedView {
    bool valid = false;
    float eye[3] = {};   // the eyes' centre (world)
    float head[3] = {};  // the head joint, steadied (world)
    float player[3] = {};  // the player's own position (world)
    float root[3] = {};    // his model's root (world)
    float raw_head[3] = {};  // the head joint as read (world)
    float forward[3] = {};  // the view's forward and up the engine was given (unit, world)
    float up[3] = {};
    // every distinct eye written this frame (the first build sees the head a game step old, the render's this step's;
    // a pass drawn from either is first person)
    float eyes[4][3] = {};
    int eye_count = 0;
    long frame = -1;
    // 0.6.2: hung at the game's own camera (a cutscene around him: CamPlan.at_game_camera); head, raw_head and root are
    // then the eye (his head was not read), player his position if it could be read
    bool at_game_camera = false;
};

// 0.6.2: the cutscene camera's basis the view hangs from (unit, world): f its forward, u its up, r = mirror * (f x u)
// (the engine's lookAt right). `level`: f its forward with the world's up taken out (looking straight up or down: its
// up's, signed so the picture's top is ahead when it looks down), u the world's up; else its whole basis (its up made
// square to its forward). False when the inputs give no basis (the caller keeps the last one).
bool game_camera_basis(const float pos[3], const float target[3], const float up[3], const float world_up[3],
                       bool level, float mirror, float r[3], float u[3], float f[3]);

// 0.6.3: each hand's web line ([0] his left, [1] his right) as its last update had it: state 1 flying out, 2 holding
// (the game plays its "web tension" sound there), 3 going; its far end in the world. False: none this step.
struct WebLine {
    int state = 0;
    float end[3] = {};
    long frame = -1;
};
bool engine_camera_web_line(int hand, WebLine& out);

void engine_camera_plan(const CamPlan& plan, long frame);
bool engine_camera_hook(Cpu& cpu);
// 0x2c313c: the web line's update (r0 the web): his web leaves the posed hand (CamPlan.web)
bool engine_camera_web_hook(Cpu& cpu);
// 0x7b6c48 (getScreenCoordinatesFrom3DPosition) and 0x18c3bc (the same, kept inside the screen's margins for the edge
// arrows): in first person, a world point to the HUD panel's pixels by the eyes (report_hudmarkers.md)
bool engine_camera_marker_hook(Cpu& cpu);
bool engine_camera_marker_edge_hook(Cpu& cpu);
// 0x333e30: the objective's 3D arrow and its distance (r0 the arrow object): in first person it would be aimed through
// the eyes' whole field of view and land far to the side; it is left out (the objective's HUD marker stays) until
// after the step
bool engine_camera_arrow_hook(Cpu& cpu);
// 0x4f7d98, the scene manager's draw (r0 the manager, r1 the root, r2 0: the pass that culls): in first person the
// main camera is built from the eyes before its occluders and cullers run (game_events.cpp: e5903000 e92d4ff0)
bool engine_camera_scene_hook(Cpu& cpu);
// 0x163384, the occluder update (r0 the manager + 0x9c8): a check only, it logs where the camera stands then
// (game_events.cpp: e5d03038 e92d4ff0); never changes anything
bool engine_camera_occluder_hook(Cpu& cpu);
// Whether the scene hook can build the camera (RedMemories' Cpu::call reachable): game_options.cpp turns the game's
// dynamic occlusion off in first person when it cannot.
bool engine_camera_scene_fix_ready();
// The game holds its play this step (its own update's skip conditions: paused or loading, a scripted scene with the
// world frozen, a menu over it): first person waits, the game's camera is shown (third person) meanwhile.
bool engine_camera_play_held();
// 0.6.1: a cutscene or an action shot (a finisher's camera) as the last step left them (cutscene.h)
CutsceneRead engine_camera_cutscene();
void engine_camera_after_step();
GameCam engine_camera_game();
OwnedView engine_camera_owned();

// For the log: calls this frame and in all, frames owned, why not owned last.
struct CamStats {
    long calls = 0, owned_frames = 0, not_active = 0, not_main = 0, no_head = 0, far_shot = 0, web_moves = 0;
    long held = 0;          // calls while the game held its play (a scripted scene, a menu, a pause)
    long web_calls = 0;     // the web line's updates seen
    // 0.6.1: why the web hook left a line alone: 0 not first person, 1 not the player, 2 its hand/start unread,
    // 3 no posed hand for it, 4 its start not his hand joint, 5 the node's bbox flag (the 0.6.0 log: 295 calls, 0 moves)
    long web_skip[6] = {};
    std::uint32_t occl_count = 0, occl_enable = 0;  // 0.6.2: the occlusion manager (M+0x9f8, M+0xa00), last scene draw
    std::uint32_t web_start_seen = 0, web_hand_node[2] = {};  // the last start not his hand, and his two hand joints
    long markers = 0, markers_placed = 0;  // the HUD's marker projections seen, and placed on the panel
    long render_calls = 0;
    long pre_actor_skips = 0;  // camera builds between the camera system's apply and the actor update, left alone
    std::uint32_t call_sites[16] = {};  // the return addresses (file) of the main camera's builds seen
    int call_site_count = 0;  // first-person camera builds from the scene's draw (0x7b7d90)
    long icons_hidden = 0;  // spider-sense icons kept out of the eyes' draw (they hang at his head: the eyes)
    long arrows_hidden = 0;
    std::uint32_t controller_vt = 0;  // the game camera's top controller's vtable (file address) and its stack's depth
    int controller_depth = 0;
    int controllers_seen = 0;         // distinct top controllers so far
    float head_to_player = 0;  // metres, the last owned frame
    float root_to_player = 0;  // metres (how far his model's root is from his own position: a stale skeleton shows)
    // 0.6.0, the scene's culling pass (engine_camera_scene_hook)
    long scene_draws = 0;      // culling passes seen (r2 0) on the main camera
    long scene_builds = 0;     // ... where the camera was built from the eyes before the occluders and cullers
    long scene_misses = 0;     // ... where the build did not leave the eyes in the camera (the log says why, once)
    float cull_was_off = 0;    // metres: where the camera stood from the eyes as the pass began (the last; before 0.6.0
                               // occluders and cullers ran from there)
    float cull_was_off_max = 0;
    long occluder_checks = 0;  // occluder updates seen in first person (engine_camera_occluder_hook)
    long occluder_off = 0;     // ... with the camera more than 5 cm from the eyes
    float threshold_game = 0;  // Culler_ProjThreshold as the game set it, and as first person draws (0: not written)
    float threshold_fp = 0;
    // 0.6.2 (render): scene draws in first person where the port wrote the occlusion's enable byte and count 0 (the
    // option is read once as the level loads: a game started in third person and switched kept the occlusion)
    long occl_turned_off = 0;
    // the city grid culler's far plane (its camera build at 0x4ca9f0 sets the camera's far to grid+0x64 first): where
    // the city's buildings end, game units (0: not seen yet), and its builds seen
    float grid_far = 0;
    long grid_builds = 0;
    // 0.6.2 cutscenes around him: frames the engine's camera was hung at the cutscene's, frames its basis was held (the
    // camera straight up or down with no up to tell), the cutscene camera's field of view (degrees, the last)
    long cine_frames = 0, cine_basis_held = 0;
    float cine_fovy_deg = 0;
};
CamStats engine_camera_stats();

}  // namespace tvr
