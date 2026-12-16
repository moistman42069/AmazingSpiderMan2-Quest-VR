// SPDX-License-Identifier: GPL-3.0-or-later
#include "vr/cutscene.h"

namespace tvr {

CutsceneView Cutscene::update(const CutsceneRead& read, double now, bool around) {
    CutsceneView v;
    if (read.playing) {
        // the game's own flag: at once, so no frame of it is seen from his head
        if (!m_on) {
            m_on = true;
            m_since = now;
            v.entered = true;
        }
        m_seen = now;
    } else if (m_on && (around ? now - m_seen >= kAfter3d : now - m_seen >= kAfter && now - m_since >= kLeast)) {
        m_on = false;
        v.left = true;
        v.seconds = now - m_since;
    }
    v.screen = m_on && !around;
    v.around = m_on && around;
    v.gap = v.around && !read.playing;
    v.black = v.screen && now - m_since < kBlack;
    return v;
}

float cutscene_screen_height(float width, int gw, int gh, bool wide_content) {
    if (wide_content || gw <= 0 || gh <= 0) return width * 9.0f / 16.0f;
    return width * static_cast<float>(gh) / static_cast<float>(gw);
}

}  // namespace tvr
