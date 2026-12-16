// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.moistman42069.tasm2revr.vr;

import java.util.Random;

/**
 * The port's own sounds, made in code (no audio files, nothing sampled): VrSound.java plays them. Plain Java (no
 * Android): tools/test_phone.py checks them on the PC (and writes each as a .wav to listen to). Stereo, 16 bit,
 * interleaved left/right, at RATE.
 * <ul>
 * <li>tap, open, close, back, unlock, error: the phone's UI;</li>
 * <li>phone_out, phone_away: taken from behind the hip and put back;</li>
 * <li>shutter: the phone's camera;</li>
 * <li>spidey_sense: a short rising, tingling shimmer (about 0.85 s): a whole-tone cluster of detuned high partials
 * gliding up a little, each with its own fast flutter (a different phase in each ear, so it moves round the head),
 * a band of fine noise fluttering with them, over a low swell rising a fifth, and a soft bell at the start.</li>
 * </ul>
 */
final class SfxSynth {
    static final int RATE = 44100;
    static final String[] NAMES = {"tap", "open", "close", "back", "unlock", "error", "phone_out", "phone_away",
        "shutter", "spidey_sense"};

    private SfxSynth() {}

    /** The sound's samples (stereo, interleaved), or an empty array for an unknown name. */
    static short[] make(String name) {
        float[][] lr = render(name);
        if (lr == null) {
            return new short[0];
        }
        return toPcm(lr[0], lr[1], 0.85f);
    }

    static float[][] render(String name) {
        switch (name) {
            case "tap": {
                float[][] o = buf(0.035);
                tone(o, 0, 0.035, 1850, 1650, 0.35, 7, 0, 0.002);
                tone(o, 0, 0.02, 3700, 3300, 0.06, 9, 0, 0.001);
                return o;
            }
            case "open": {
                float[][] o = buf(0.11);
                tone(o, 0, 0.05, 880, 900, 0.30, 3, 0, 0.003);
                tone(o, 0.045, 0.065, 1320, 1340, 0.30, 4, 0, 0.003);
                return o;
            }
            case "close":
            case "back": {
                float[][] o = buf(0.11);
                tone(o, 0, 0.05, 1320, 1300, 0.26, 3, 0, 0.003);
                tone(o, 0.045, 0.065, 880, 860, 0.26, 4, 0, 0.003);
                return o;
            }
            case "unlock": {
                float[][] o = buf(0.24);
                double[] notes = {1046.5, 1318.5, 1568.0};
                for (int i = 0; i < 3; i++) {
                    tone(o, i * 0.055, 0.13, notes[i], notes[i], 0.22, 4, (i - 1) * 0.35, 0.003);
                }
                return o;
            }
            case "error": {
                float[][] o = buf(0.2);
                for (int i = 0; i < 2; i++) {
                    tone(o, i * 0.1, 0.08, 220, 210, 0.25, 2, 0, 0.003);
                    tone(o, i * 0.1, 0.08, 330, 315, 0.12, 2, 0, 0.003);
                }
                return o;
            }
            case "phone_out": {
                float[][] o = buf(0.2);
                noise(o, 0, 0.12, 0.12, 4, 0.05, 11);  // the sleeve of the suit: a soft whoosh
                tone(o, 0.03, 0.07, 660, 680, 0.24, 3, 0, 0.003);
                tone(o, 0.09, 0.10, 990, 1000, 0.24, 4, 0, 0.003);
                return o;
            }
            case "phone_away": {
                float[][] o = buf(0.2);
                tone(o, 0, 0.07, 990, 980, 0.22, 3, 0, 0.003);
                tone(o, 0.06, 0.10, 620, 600, 0.22, 4, 0, 0.003);
                noise(o, 0.06, 0.13, 0.10, 4, 0.05, 12);
                return o;
            }
            case "shutter": {
                float[][] o = buf(0.14);
                noise(o, 0, 0.045, 0.55, 6, 0.9, 13);
                noise(o, 0.06, 0.07, 0.40, 7, 0.7, 14);
                tone(o, 0, 0.03, 2400, 1800, 0.08, 8, 0, 0.001);
                return o;
            }
            case "spidey_sense":
                return spideySense();
            default:
                return null;
        }
    }

    private static float[][] spideySense() {
        final double len = 0.85;
        float[][] o = buf(len);
        int n = o[0].length;
        // the shimmer's swell: up over the first 0.35 s (slow, then faster), held, then away
        double[] shimmerEnv = new double[n];
        for (int i = 0; i < n; i++) {
            double t = i / (double) RATE;
            double e;
            if (t < 0.35) {
                e = Math.pow(t / 0.35, 1.6);
            } else if (t < 0.52) {
                e = 1.0;
            } else {
                e = Math.exp(-(t - 0.52) * 9.0);
            }
            e *= Math.min(1.0, (len - t) / 0.03);  // (no click at the end)
            shimmerEnv[i] = e;
        }
        // a whole-tone cluster high up (D7 E7 F#7 G#7 A#7 C8), each partial detuned a little in each ear
        double[] base = {2349.3, 2637.0, 2960.0, 3322.4, 3729.3, 4186.0};
        double[] gain = {0.20, 0.17, 0.15, 0.13, 0.11, 0.09};
        double[] flutter = {17.0, 21.5, 19.0, 26.0, 23.0, 29.0};  // Hz: fast tremolo
        double[] detune = {4.0, -5.5, 6.5, -3.5, 8.0, -7.0};
        for (int p = 0; p < base.length; p++) {
            for (int ch = 0; ch < 2; ch++) {
                double phase = 0, f0 = base[p] + (ch == 0 ? detune[p] : -detune[p]);
                double trem0 = (ch == 0 ? 0.0 : Math.PI * 0.75) + p * 1.3;
                for (int i = 0; i < n; i++) {
                    double t = i / (double) RATE;
                    double f = f0 * (1.0 + 0.06 * Math.min(1.0, t / 0.6));  // a glide up of 6 %
                    phase += 2 * Math.PI * f / RATE;
                    double trem = 0.35 + 0.65 * (0.5 + 0.5 * Math.sin(2 * Math.PI * flutter[p] * t + trem0));
                    o[ch][i] += (float) (Math.sin(phase) * gain[p] * trem * shimmerEnv[i]);
                }
            }
        }
        // the tingle: fine noise (white less its own slow part), fluttering at 23 Hz, opposite in each ear
        Random r = new Random(1962);
        double slow = 0;
        for (int i = 0; i < n; i++) {
            double t = i / (double) RATE;
            double w = r.nextDouble() * 2 - 1;
            slow += (w - slow) * 0.15;
            double fine = w - slow;
            double tr = 0.5 + 0.5 * Math.sin(2 * Math.PI * 23.0 * t);
            double v = fine * 0.07 * shimmerEnv[i];
            o[0][i] += (float) (v * tr);
            o[1][i] += (float) (v * (1 - tr));
        }
        // the low swell: 98 Hz rising a fifth to 147 Hz, its octave softly, gently rounded; peaks at 0.4 s
        double phase = 0;
        for (int i = 0; i < n; i++) {
            double t = i / (double) RATE;
            double f = 98.0 * Math.pow(1.5, Math.min(1.0, t / 0.55));
            phase += 2 * Math.PI * f / RATE;
            double e = t < 0.4 ? Math.sin(0.5 * Math.PI * t / 0.4) : Math.exp(-(t - 0.4) * 6.0);
            e *= Math.min(1.0, (len - t) / 0.05);
            double s = Math.sin(phase) + 0.3 * Math.sin(2 * phase);
            double v = Math.tanh(s * 1.2) * 0.30 * e;
            o[0][i] += (float) v;
            o[1][i] += (float) v;
        }
        // a soft bell as it begins (the moment it is felt)
        tone(o, 0, 0.45, 1760, 1760, 0.12, 7, 0, 0.002);
        tone(o, 0, 0.30, 3520, 3520, 0.04, 9, 0, 0.002);
        return o;
    }

    // ---- building blocks

    private static float[][] buf(double seconds) {
        int n = (int) Math.round(seconds * RATE);
        return new float[][] {new float[n], new float[n]};
    }

    /** A sine from f0 to f1 Hz from `start` for `length` s: a quick attack, an exponential decay; `pan` -1..1. */
    private static void tone(float[][] o, double start, double length, double f0, double f1, double gain, double decay,
                             double pan, double attack) {
        int s0 = (int) Math.round(start * RATE), len = (int) Math.round(length * RATE);
        double phase = 0;
        double gl = gain * Math.min(1.0, 1.0 - pan), gr = gain * Math.min(1.0, 1.0 + pan);
        for (int i = 0; i < len; i++) {
            int at = s0 + i;
            if (at >= o[0].length) {
                break;
            }
            double t = i / (double) len;
            double f = f0 + (f1 - f0) * t;
            phase += 2 * Math.PI * f / RATE;
            double env = Math.min(1.0, i / (attack * RATE)) * Math.exp(-decay * t) * Math.min(1.0, (len - i) / (0.004 * RATE));
            double v = Math.sin(phase) * env;
            o[0][at] += (float) (v * gl);
            o[1][at] += (float) (v * gr);
        }
    }

    /** Noise, smoothed by `smooth` (1 raw .. 0.01 dull), decaying. */
    private static void noise(float[][] o, double start, double length, double gain, double decay, double smooth, long seed) {
        int s0 = (int) Math.round(start * RATE), len = (int) Math.round(length * RATE);
        Random r = new Random(seed);
        double last = 0;
        for (int i = 0; i < len; i++) {
            int at = s0 + i;
            if (at >= o[0].length) {
                break;
            }
            double t = i / (double) len;
            last += (r.nextDouble() * 2 - 1 - last) * smooth;
            double env = Math.min(1.0, i / (0.002 * RATE)) * Math.exp(-decay * t) * Math.min(1.0, (len - i) / (0.004 * RATE));
            o[0][at] += (float) (last * env * gain);
            o[1][at] += (float) (last * env * gain);
        }
    }

    /** Both channels to 16-bit, interleaved; scaled down only if a peak passes `ceiling` (never clipped). */
    static short[] toPcm(float[] l, float[] r, float ceiling) {
        float peak = 0;
        for (int i = 0; i < l.length; i++) {
            peak = Math.max(peak, Math.max(Math.abs(l[i]), Math.abs(r[i])));
        }
        float k = peak > ceiling ? ceiling / peak : 1f;
        short[] out = new short[l.length * 2];
        for (int i = 0; i < l.length; i++) {
            out[2 * i] = (short) Math.round(Math.max(-1f, Math.min(1f, l[i] * k)) * 32767f);
            out[2 * i + 1] = (short) Math.round(Math.max(-1f, Math.min(1f, r[i] * k)) * 32767f);
        }
        return out;
    }
}
