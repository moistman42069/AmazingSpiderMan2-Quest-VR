// SPDX-License-Identifier: GPL-3.0-or-later
// 0.6.3: the game's own sound felt in the hands (the owner: "all relevant game moments ... even during cutscenes"): an
// explosion, a crash, a heavy blow, thunder, whatever the game plays, in play and in a cutscene alike. The runtime plays
// the game's mix through OpenSL ES; sound_feel_install takes its slCreateEngine import and looks on at the buffers it
// hands over (it changes nothing in them).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace tvr {

// What of a stream of sound is a blow: how far its low end (under about 140 Hz) and its whole loudness jump over what
// they have been for the last second and a half. Steady music, engines and voices raise the second and are not felt.
class SoundFeel {
public:
    void format(int rate, int channels) {
        m_rate = std::clamp(rate, 4000, 96000);
        m_channels = std::clamp(channels, 1, 8);
        m_k = 1.0f - std::exp(-2.0f * 3.14159265f * 140.0f / static_cast<float>(m_rate));
        m_block = std::max(32, m_rate / 200);  // 5 ms
    }
    // `frames` frames of signed 16-bit sound; returns the strongest blow in them, 0..1
    float feed(const std::int16_t* pcm, int frames) {
        float most = 0;
        for (int i = 0; i < frames; i++) {
            float x = 0;
            for (int c = 0; c < m_channels; c++) x += static_cast<float>(pcm[i * m_channels + c]);
            x /= 32768.0f * static_cast<float>(m_channels);
            m_lp1 += (x - m_lp1) * m_k;
            m_lp2 += (m_lp1 - m_lp2) * m_k;
            m_low += m_lp2 * m_lp2;
            m_all += x * x;
            if (++m_n >= m_block) {
                most = std::max(most, step(std::sqrt(m_low / static_cast<float>(m_n)),
                                           std::sqrt(m_all / static_cast<float>(m_n))));
                m_n = 0;
                m_low = m_all = 0;
            }
        }
        return most;
    }

private:
    float step(float low, float all) {
        const float dt = static_cast<float>(m_block) / static_cast<float>(m_rate);
        const float over_low = low - 1.8f * m_slow_low - 0.035f;
        const float over_all = all - 2.6f * m_slow_all - 0.10f;
        const float k = dt / 1.5f;  // what it has been: rises and falls over a second and a half
        m_slow_low += (low - m_slow_low) * k;
        m_slow_all += (all - m_slow_all) * k;
        const float hit = std::max(over_low * 5.5f, over_all * 1.8f);
        return std::isfinite(hit) ? std::clamp(hit, 0.0f, 1.0f) : 0.0f;
    }
    int m_rate = 44100, m_channels = 2, m_block = 220, m_n = 0;
    float m_k = 0.02f, m_lp1 = 0, m_lp2 = 0, m_low = 0, m_all = 0, m_slow_low = 0, m_slow_all = 0;
};

struct SoundFeelStats {
    long buffers = 0;      // buffers heard
    long blows = 0;        // reads that gave one (0.25 or more)
    float most = 0;        // the strongest since the last call
    int rate = 0, channels = 0;
};
// The strongest blow heard since the last call (0..1); the game's thread, once a frame.
float sound_feel_take();
SoundFeelStats sound_feel_stats();
// 0.6.4: the game held while the Quest menu is up (tasm2vr.cpp hold_frame): its sound hushed (silence handed on in
// place of each buffer) until let go.
void sound_feel_hush(bool on);
}  // namespace tvr
