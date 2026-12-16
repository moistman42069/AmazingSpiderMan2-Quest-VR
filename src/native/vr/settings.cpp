// SPDX-License-Identifier: GPL-3.0-or-later
#include "vr/settings.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "core/log.h"

#ifndef TASM2VR_PACKAGE
#define TASM2VR_PACKAGE "io.github.moistman42069.tasm2revr"
#endif

namespace tvr {

Settings g_settings;

namespace {

std::set<std::string> g_seen;
bool g_seen_loaded = false;

std::map<std::string, std::string> read_pairs(const std::string& path) {
    std::map<std::string, std::string> out;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const size_t eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos) {
            continue;
        }
        out[line.substr(0, eq)] = line.substr(eq + 1);
    }
    return out;
}

}  // namespace

void settings_load() {
    Settings& s = g_settings;
    s.data_folder = std::string("/data/data/") + TASM2VR_PACKAGE + "/files";
    s.folder = std::string("/storage/emulated/0/Android/data/") + TASM2VR_PACKAGE + "/files";
    const auto kv = read_pairs(s.data_folder + "/vr_settings.txt");
    const auto f = [&](const char* key, float& v, float lo, float hi) {
        auto it = kv.find(key);
        if (it != kv.end()) v = std::clamp(static_cast<float>(std::atof(it->second.c_str())), lo, hi);
    };
    const auto i = [&](const char* key, int& v, int lo, int hi) {
        auto it = kv.find(key);
        if (it != kv.end()) v = std::clamp(std::atoi(it->second.c_str()), lo, hi);
    };
    const auto b = [&](const char* key, bool& v) {
        auto it = kv.find(key);
        if (it != kv.end()) v = it->second == "1" || it->second == "true";
    };
    i("view", s.view, 0, 1);
    i("camera", s.camera, 0, 1);
    f("world_scale", s.world_scale, 20.0f, 500.0f);
    b("level_horizon", s.level_horizon);
    b("body_fade", s.body_fade);
    i("fp_body", s.fp_body, 0, 1);
    i("cutscenes", s.cutscenes, 0, 1);
    f("screen_distance", s.screen_distance, 1.0f, 6.0f);
    f("screen_width", s.screen_width, 1.0f, 8.0f);
    f("hud_distance", s.hud_distance, 0.6f, 4.0f);
    f("hud_width", s.hud_width, 0.4f, 4.0f);
    i("minimap", s.minimap, 0, 2);
    i("render_height", s.render_height, 540, 2160);
    f("refresh", s.refresh, 60.0f, 120.0f);
    i("foveation", s.foveation, 0, 4);
    b("foveation_dynamic", s.foveation_dynamic);
    b("boost", s.boost);
    if (kv.count("cpu_level") == 0 && kv.count("boost") != 0) s.cpu_level = s.boost ? 3 : 2;
    if (kv.count("gpu_level") == 0 && kv.count("boost") != 0) s.gpu_level = s.boost ? 3 : 2;
    i("cpu_level", s.cpu_level, 0, 3);
    i("gpu_level", s.gpu_level, 0, 3);
    i("sharpen", s.sharpen, 0, 2);
    b("shared_shadows", s.shared_shadows);
    i("space_warp", s.space_warp, 0, 2);
    b("profile", s.profile);
    i("shadows", s.shadows, 0, 2);
    b("people_shadows", s.people_shadows);
    i("detail_distance", s.detail_distance, 0, 2);
    i("view_distance", s.view_distance, 0, 1);
    f("game_fov", s.game_fov, 1.0f, 1.8f);
    i("crowds", s.crowds, 0, 2);
    i("effects", s.effects, 0, 1);
    b("show_perf", s.show_perf);
    b("left_handed", s.left_handed);
    f("deadzone", s.deadzone, 0.0f, 0.6f);
    i("turn", s.turn, 0, 1);
    f("turn_speed", s.turn_speed, 0.3f, 2.5f);
    f("snap_degrees", s.snap_degrees, 15.0f, 90.0f);
    b("move_by_head", s.move_by_head);
    b("gestures", s.gestures);
    b("head_dodge", s.head_dodge);
    b("palm_counter", s.palm_counter);
    f("punch_speed", s.punch_speed, 0.8f, 3.5f);
    b("swing_steer", s.swing_steer);
    i("swing_style", s.swing_style, 0, 1);
    i("web_attach", s.web_attach, 0, 1);
    b("swing_zip", s.swing_zip);
    b("swing_boost", s.swing_boost);
    b("spidey_sense", s.spidey_sense);
    f("spidey_sense_cooldown", s.spidey_sense_cooldown, 5.0f, 120.0f);
    b("air_flip", s.air_flip);
    b("phone_menus", s.phone_menus);
    f("phone_width", s.phone_width, 0.15f, 0.6f);
    b("hand_touch", s.hand_touch);
    b("haptics", s.haptics);
    f("haptic_strength", s.haptic_strength, 0.0f, 1.5f);
    b("haptic_combat", s.haptic_combat);
    b("haptic_swing", s.haptic_swing);
    b("haptic_touch", s.haptic_touch);
    b("haptic_menu", s.haptic_menu);
    b("haptic_sound", s.haptic_sound);
    i("eye_test", s.eye_test, 0, 5);
    b("hints", s.hints);
    b("vignette", s.vignette);
    f("vignette_strength", s.vignette_strength, 0.0f, 1.0f);
    b("snap_blink", s.snap_blink);
    LOGI("settings: %s view, %.0f units/m, %dp, %.0f Hz, foveation %d%s, CPU %d GPU %d, level %d, hints %d (%zu saved)",
         s.view == 0 ? "3D" : "big screen", s.world_scale, s.render_height, s.refresh, s.foveation,
         s.foveation_dynamic ? " dynamic" : "", s.cpu_level, s.gpu_level, s.level_horizon ? 1 : 0, s.hints ? 1 : 0,
         kv.size());
    LOGI("settings: the game's shadows %d (people %d), detail distance %d, view distance %d, crowds %d, effects %d, "
         "shadows drawn once %d, the game's FOV x%.2f, smoother motion %s, first-person body %s, cutscenes %s",
         s.shadows, s.people_shadows ? 1 : 0, s.detail_distance, s.view_distance, s.crowds, s.effects,
         s.shared_shadows ? 1 : 0, s.game_fov, s.space_warp == 0 ? "off" : s.space_warp == 1 ? "on" : "by itself",
         s.fp_body ? "full (IK)" : "neck camera", s.cutscenes == 0 ? "around you in 3D" : "on a screen");
    // 0.6.0: every option as the launcher saved it (key=value), so a log says exactly what the test ran with; on a
    // later load (changed in the headset) only what changed
    static std::map<std::string, std::string> s_logged;
    static bool s_logged_once = false;
    if (s_logged_once) {
        std::string changed;
        for (const auto& [key, value] : kv) {
            const auto it = s_logged.find(key);
            if (it == s_logged.end() || it->second != value)
                changed += " " + key + " " + (it == s_logged.end() ? std::string("(unset)") : it->second) + " -> " + value;
        }
        for (const auto& [key, value] : s_logged) {
            if (kv.count(key) == 0) changed += " " + key + " " + value + " -> (unset)";
        }
        if (changed.size() > 900) changed.resize(900);
        LOGI("settings changed:%s", changed.empty() ? " nothing" : changed.c_str());
        s_logged = kv;
        return;
    }
    s_logged = kv;
    s_logged_once = true;
    std::string line;
    int part = 0;
    for (const auto& [key, value] : kv) {
        const std::string pair = key + "=" + value;
        if (!line.empty() && line.size() + pair.size() + 1 > 900) {
            LOGI("settings, saved (%d): %s", ++part, line.c_str());
            line.clear();
        }
        if (!line.empty()) line += ' ';
        line += pair;
    }
    if (!line.empty() || part == 0) LOGI("settings, saved (%d): %s", ++part, line.empty() ? "(none: every default)" : line.c_str());
}

bool first_time(const char* key) {
    const std::string path = g_settings.data_folder + "/vr_hints_seen.txt";
    if (!g_seen_loaded) {
        g_seen_loaded = true;
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty()) g_seen.insert(line);
        }
    }
    if (g_seen.count(key) != 0) {
        return false;
    }
    g_seen.insert(key);
    std::ofstream out(path, std::ios::app);
    out << key << '\n';
    return true;
}

}  // namespace tvr
