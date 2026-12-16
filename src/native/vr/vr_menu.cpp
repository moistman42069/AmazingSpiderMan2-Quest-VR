// SPDX-License-Identifier: GPL-3.0-or-later
#include "vr/vr_menu.h"

#include <cstdio>
#include <cstring>

#include "core/log.h"
#include "vr/settings.h"

namespace tvr {

QuickActions VrMenu::update(const quest::Controls& c, double now) {
    QuickActions out;
    const bool both = c.left_click && c.right_click;
    // 0.6.2 (the owner, standing): both sticks clicked = recentre, at once, and nothing else. The view (first or third
    // person, the big screen) changes only in the VR menu.
    if (both && !m_both_down) {
        m_both_down = true;
        m_both_since = now;
        m_long_done = true;
        out.recentre = true;
    }
    if (!both) m_both_down = false;
    out.chord_held = m_both_down;
    return out;
}

void VrMenu::note(const char* text, double seconds, double now) {
    std::snprintf(m_text, sizeof m_text, "%s", text);
    m_until = now + seconds;
    m_is_hint = false;
    m_dirty = true;
}

void VrMenu::hint(const char* key, const char* text, double now) {
    if (!g_settings.hints || m_quiet || !first_time(key)) {
        return;
    }
    LOGI("vr: hint %s shown%s", key, m_text[0] != 0 && now < m_until ? " (after the card showing)" : "");  // 0.6.0
    if (m_text[0] != 0 && now < m_until) {
        if (m_waiting.size() < 6) m_waiting.emplace_back(text);  // after the one showing
        return;
    }
    note(text, 7.0, now);
    m_is_hint = true;
}

void VrMenu::show(quest::Headset& headset, double now, void* ctx) {
    if (m_quiet && m_is_hint && m_text[0] != 0 && now < m_until) {  // a fight began: the rest of it afterwards
        m_waiting.emplace_front(m_text);
        m_until = now;
    }
    if (!m_quiet && (m_text[0] == 0 || now >= m_until) && !m_waiting.empty()) {
        note(m_waiting.front().c_str(), 7.0, now);
        m_is_hint = true;
        m_waiting.pop_front();
    }
    const bool want = m_text[0] != 0 && now < m_until;
    if (want && (m_dirty || !m_shown)) {
        headset.show_notice(m_text);
        if (m_card != nullptr) {
            const std::uint8_t* picture = m_card(ctx, m_text);
            if (picture != nullptr) headset.show_notice_picture(picture);
        }
        m_shown = true;
        m_dirty = false;
    } else if (!want && m_shown) {
        headset.show_notice(nullptr);
        m_shown = false;
        m_text[0] = 0;
    }
}

}  // namespace tvr
