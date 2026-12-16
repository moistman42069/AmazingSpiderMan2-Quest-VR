// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: the in-headset actions that are the port's, not the game's, and the short notes it shows.
//
//   Both sticks clicked together      3D / big screen
//   Both sticks clicked, held 1 s     recentre the view (the headset's own recentre does it too)
//   Menu held 1 s                     the VR options (tasm2vr.cpp, InGameOptions.java); a tap is the game's Start
//
// Notes (hints, on unless the launcher turns them off) show once, the first times something is new; a hint that comes
// while another note shows waits its turn.
#pragma once

#include <cstdint>
#include <deque>
#include <string>

#include "pad.h"
#include "xr.h"

namespace tvr {

struct QuickActions {
    bool recentre = false;
    bool chord_held = false;  // both sticks are down: their clicks are the port's, not the game's
};

class VrMenu {
public:
    // Each frame, with the controllers.
    QuickActions update(const quest::Controls& c, double now);
    // A note ahead of the eyes for `seconds`.
    void note(const char* text, double seconds, double now);
    // A note shown once ever (if hints are on): `key` remembers it.
    void hint(const char* key, const char* text, double now);
    // 0.6.3 (the owner: "shit kept popping up during me trying to fight"): while on, no hint shows or is spent, and one
    // that was showing goes; they come after the fight.
    void quiet(bool on) { m_quiet = on; }
    // Shows or clears the note on the headset. `ctx` goes to the picture maker (set_card).
    void show(quest::Headset& headset, double now, void* ctx = nullptr);
    // The note's words as a picture (quest::kCardWidth x kCardHeight, GL rows), or null for the headset's own letters.
    using Card = const std::uint8_t* (*)(void* ctx, const char* text);
    void set_card(Card card) { m_card = card; }

private:
    std::deque<std::string> m_waiting;
    Card m_card = nullptr;
    bool m_both_down = false;
    double m_both_since = 0;
    bool m_long_done = false;
    char m_text[256] = {};
    double m_until = 0;
    bool m_shown = false;
    bool m_dirty = false;
    bool m_quiet = false;
    bool m_is_hint = false;  // what shows is a hint (a note answers something the player did)
};

}  // namespace tvr
