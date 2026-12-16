// SPDX-License-Identifier: GPL-3.0-or-later
#include "vr/game_options.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

#include "core/log.h"
#include "vr/engine_camera.h"
#include "vr/player.h"
#include "vr/settings.h"

namespace tvr {
namespace {

struct Value {
    const char* key;
    double value;
    const char* option;          // the port's option that set it (the log)
    std::atomic<bool> told{false};
    Value(const char* k, double v, const char* o) : key(k), value(v), option(o) {}
    Value(const Value& o) : key(o.key), value(o.value), option(o.option) {}
};

std::vector<Value>* g_values = nullptr;
std::once_flag g_once;
std::atomic<int> g_answered{0};

// The safe fallback for "things de-rendering" in first person (report_cull.md, session 16): true turns the game's
// dynamic occlusion off in first person always. false (the default) keeps it, the occluders built from the eyes.
// 0.6.2: TRUE. The owner's 0.6.1 test: buildings missing where he looks and slipping into view, though the occluders
// were built from the eyes (1 of 2077 off): the list is rebuilt only every 3rd draw (report_culling 2), so in a swing or a
// head turn it hides what the eyes already see. The game's own low profiles run without it.
constexpr bool kOcclusionOffInFirstPerson = true;

// The values, from the options as the game started (settings.cpp; the headset's changes keep them until the next
// start). "The game's own" leaves a key out: the profile the game (and RedMemories' runtime) chose answers.
void build() {
    auto* v = new std::vector<Value>();
    const Settings& s = g_settings;
    // a phone's saving that narrows what is drawn at the edges of the view (vr_data.py also turns it off in the file)
    v->emplace_back("EnableFovReduction", 0, "the port (always)");
    // Shadows: 0 off, 1 on, 2 on but off while swinging fast (the game's own top profiles)
    v->emplace_back("ShadowMapping", s.shadows != 0 ? 1 : 0, "Shadows");
    v->emplace_back("EnableNoShadowsWhenSwinging", s.shadows == 2 ? 1 : 0, "Shadows");
    const double people = s.people_shadows ? 1 : 0;
    v->emplace_back("PedestrianShadowMapping", people, "Shadows of people");
    v->emplace_back("QuestNpcShadowMapping", people, "Shadows of people");
    v->emplace_back("EnemyShadowMapping", people, "Shadows of people");
    // Detail distance: what is drawn at all (the culler's clip distance) and where models drop to their simpler
    // versions (the streaming LOD ranges), in the game's centimetres. Near: its own mid phone profile's; far: the most
    // the file allows.
    if (s.detail_distance == 0) {
        v->emplace_back("Culler_ClipDistance", 6500.0, "Detail distance");
        v->emplace_back("Streaming_LOD0_Range", 5000, "Detail distance");
        v->emplace_back("Streaming_LOD1_Range", 16000, "Detail distance");
        v->emplace_back("Streaming_MaxLodDistance", 16000, "Detail distance");
        // 0.6.0 (the step's cost: report_stepcost.md): fewer city props made and kept, the values of the game's own
        // low phone profiles (OBJ_RemoveLevel 1: GPU_0..GPU_4; OBJ_CreateLevel 2: MEM_0..MEM_2)
        v->emplace_back("OBJ_RemoveLevel", 1, "Detail distance");
        v->emplace_back("OBJ_CreateLevel", 2, "Detail distance");
    } else if (s.detail_distance == 2) {
        v->emplace_back("Culler_ClipDistance", 10000.0, "Detail distance");
        v->emplace_back("Streaming_LOD0_Range", 8000, "Detail distance");
        v->emplace_back("Streaming_LOD1_Range", 29000, "Detail distance");
        v->emplace_back("Streaming_MaxLodDistance", 30000, "Detail distance");
        v->emplace_back("Streaming_RadiusAdd", 70000, "Detail distance");
        v->emplace_back("Streaming_RadiusSafe", 75000, "Detail distance");
        // 0.6.3 the missing walls (report_stream.md): the game keeps the near city in two pools of a fixed size, and a
        // piece that does not fit is left out (a whole building where its pieces go together). At these distances the
        // city needs up to 15.5 MB of vertices and 8.8 units of indices (of 128 KB); the headset's profile has 14 and
        // 7: too small at half of the city's places. These two take their place, with a fifth to spare and more.
        v->emplace_back("ForceVertexBufferSize", 22, "Detail distance");
        v->emplace_back("ForceIndexBufferSize", 13, "Detail distance");
    }
    // The game's FOV (0.5.0): its camera data load (0x2261ec -> 0x225aa0) multiplies the six camera profiles' FOV by
    // these factors every time (Ground: profiles 0-4, Air: 5) and moves the camera back by MoveBack*4*(factor-1):
    // the factor widens what the game draws round its camera (the eyes' pictures are their own: the eye correction
    // replaces the game's projection), the move back is held at 0 so the camera stays where the game puts it.
    if (std::fabs(s.game_fov - 1.0f) > 0.01f) {
        v->emplace_back("FovReductionFactorGround", s.game_fov, "Drawn around you");
        v->emplace_back("FovReductionFactorAir", s.game_fov, "Drawn around you");
        v->emplace_back("FovReductionMoveBackAmount", 0.0, "Drawn around you");
    }
    // View distance: the camera's far plane (the skyline), 5 km as the game's top profiles
    if (s.view_distance == 1) v->emplace_back("CameraFarValue", 500000.0, "View distance");
    // Crowds and traffic
    if (s.crowds == 0) {
        // 0.6.0: the processor is what holds the frame back (HANDOFF 15.4 A): the game's own low phone profiles'
        // values (GPU_0/GPU_1: 8 people, 5 cars in the pool, 5 simple cars, no dynamic count; CPU_C1/C2: no full car
        // AI, no traffic lights' logic; GPU_0: Anim_FrameSkip_InSight 10, _Distance 2000: the animation steps of actors
        // further than 20 m thinned, INFERRED from the names and the profiles: their readers were not traced)
        v->emplace_back("NPC_PedestrianPoolSize", 8, "Crowds and traffic");
        v->emplace_back("Vehicle_VehiclePoolCount", 5, "Crowds and traffic");
        v->emplace_back("Vehicle_BasicVehicleCount", 5, "Crowds and traffic");
        v->emplace_back("Vehicle_IsDynamicCount", 0, "Crowds and traffic");
        v->emplace_back("Vehicle_FullAI", 0, "Crowds and traffic");
        v->emplace_back("Traffic_HasSemaphore", 0, "Crowds and traffic");
        v->emplace_back("Anim_FrameSkip_InSight", 10, "Crowds and traffic");
        v->emplace_back("Anim_FrameSkip_Distance", 2000, "Crowds and traffic");
    } else if (s.crowds == 2) {
        v->emplace_back("NPC_PedestrianPoolSize", 30, "Crowds and traffic");
        v->emplace_back("Vehicle_VehiclePoolCount", 45, "Crowds and traffic");
        v->emplace_back("Vehicle_BasicVehicleCount", 20, "Crowds and traffic");
    }
    // Dynamic occlusion (boxes hidden behind big occluders, rebuilt every 3rd draw from the camera): first person
    // builds the camera from the eyes before the occluders update (engine_camera_scene_hook). Without that (the
    // runtime's Cpu::call unreachable) they would be built from the game's third-person camera and hide what the eyes
    // see: off in first person then (the game's low profiles have it off; it costs draws).
    // 0.6.2 (the owner: things popping in and out in cutscenes and on the cinema screen too): off in EVERY view in the
    // headset, not only first person. Its list, rebuilt every 3rd draw, hides whole meshes (a building's section, a
    // person, a prop) that are in view. engine_camera_scene_hook also clears it at run time for every scene draw.
    (void)kOcclusionOffInFirstPerson;
    v->emplace_back("EnableDynamicOcclusion", 0, "the port (every view: it hides meshes that are in view)");
    // Effects (particles): full, or half of them with the least seen left out
    v->emplace_back("SP_Ratio", s.effects == 0 ? 0.5 : 1.0, "Effects");
    v->emplace_back("SP_RemoveLevel", s.effects == 0 ? 1 : 0, "Effects");
    g_values = v;
    LOGI("game options: %zu of the game's profile values come from the port's options (each logs when the game reads it)",
         v->size());
}

// The key the game asks for: r1 is a const std::string& (the game's GNU string: the object holds the characters'
// address, the length is 12 bytes before them). Anything unreadable: not ours.
Value* lookup(const std::uint32_t* r) {
    std::call_once(g_once, build);
    if (g_values == nullptr) return nullptr;
    std::uint32_t chars = 0, len = 0;
    if (!guest_read(r[1], &chars, 4) || chars < 0x10000 || !guest_read(chars - 12, &len, 4)) return nullptr;
    if (len < 4 || len > 48) return nullptr;
    char key[49];
    if (!guest_read(chars, key, len)) return nullptr;
    key[len] = 0;
    for (Value& v : *g_values) {
        if (std::strlen(v.key) == len && std::memcmp(v.key, key, len) == 0) return &v;
    }
    return nullptr;
}

void told(Value& v, const char* as) {
    if (!v.told.exchange(true)) {
        g_answered.fetch_add(1);
        LOGI("game options: %s = %s %g (%s)", v.key, as, v.value, v.option);
    }
}

}  // namespace

bool option_bool_hook(Cpu& cpu) {
    std::uint32_t* r = guest_regs(cpu);
    if (r == nullptr) return false;
    Value* v = lookup(r);
    if (v == nullptr) return false;
    r[0] = v->value != 0 ? 1u : 0u;
    told(*v, "bool");
    return true;
}

bool option_int_hook(Cpu& cpu) {
    std::uint32_t* r = guest_regs(cpu);
    if (r == nullptr) return false;
    Value* v = lookup(r);
    if (v == nullptr) return false;
    r[0] = static_cast<std::uint32_t>(static_cast<std::int32_t>(std::lround(v->value)));
    told(*v, "int");
    return true;
}

bool option_float_hook(Cpu& cpu) {
    std::uint32_t* r = guest_regs(cpu);
    if (r == nullptr) return false;
    Value* v = lookup(r);
    if (v == nullptr) return false;
    const float f = static_cast<float>(v->value);
    std::memcpy(&r[0], &f, 4);
    told(*v, "float");
    return true;
}

}  // namespace tvr
