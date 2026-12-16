// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.moistman42069.tasm2revr.vr;

import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Log;

import java.util.HashMap;
import java.util.Map;

/**
 * The port's own short sounds (SfxSynth: made in code), played from Java (the phone, PhoneUi) and from native code
 * (src/native/vr/tasm2vr.cpp: the phone out and away; the lead's Spidey-sense button). Native calls
 * {@link #play(String, float)}: static, signature (Ljava/lang/String;F)V, from any thread; it returns at once (the
 * sound is made and played on this class's own thread) and never throws.
 * <p>
 * No audio focus is asked for: the sounds and the phone's music mix with the game's own sound (its OpenSL output keeps
 * playing; a phone's click does not stop a city). Each sound is a static AudioTrack kept for the next time.
 */
public final class VrSound {
    private static final String TAG = "TASM2VR";
    private static HandlerThread thread;
    private static Handler handler;
    private static final Map<String, AudioTrack> tracks = new HashMap<>();
    private static volatile boolean released;
    private static volatile long played;
    private static volatile String last = "";

    private VrSound() {}

    private static synchronized Handler handler() {
        if (handler == null) {
            thread = new HandlerThread("tasm2vr-sound");
            thread.start();
            handler = new Handler(thread.getLooper());
        }
        return handler;
    }

    /** The game held or going on (the Quest menu, from the native side): the phone's music waits with it. */
    public static void hold(boolean on) {
        PhoneMusic.hold(on);
    }

    /**
     * Plays one of SfxSynth.NAMES ("tap", "open", "close", "back", "unlock", "error", "phone_out", "phone_away",
     * "shutter", "spidey_sense") at `gain` (0..1, 1 its full level). The same sound again restarts it.
     */
    public static void play(final String name, final float gain) {
        if (name == null || released) {
            return;
        }
        try {
            handler().post(new Runnable() {
                @Override
                public void run() {
                    playNow(name, Math.max(0f, Math.min(1f, gain)));
                }
            });
        } catch (Throwable e) {
            Log.w(TAG, "vr sound: " + name + " not played", e);
        }
    }

    /** For the log: sounds played so far and the last one's name. */
    static String summary() {
        return played + " (last " + (last.isEmpty() ? "none" : last) + ")";
    }

    /** The game quits: the tracks given back. */
    static void release() {
        released = true;
        try {
            handler().post(new Runnable() {
                @Override
                public void run() {
                    for (AudioTrack t : tracks.values()) {
                        try {
                            t.release();
                        } catch (Throwable ignored) {
                            // gone already
                        }
                    }
                    tracks.clear();
                }
            });
        } catch (Throwable ignored) {
            // nothing to give back
        }
    }

    private static void playNow(String name, float gain) {
        try {
            AudioTrack track = tracks.get(name);
            if (track == null) {
                short[] pcm = SfxSynth.make(name);
                if (pcm.length == 0) {
                    Log.w(TAG, "vr sound: no sound called " + name);
                    return;
                }
                track = new AudioTrack.Builder()
                    .setAudioAttributes(new AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_GAME)
                        .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION)
                        .build())
                    .setAudioFormat(new AudioFormat.Builder()
                        .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                        .setSampleRate(SfxSynth.RATE)
                        .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO)
                        .build())
                    .setBufferSizeInBytes(pcm.length * 2)
                    .setTransferMode(AudioTrack.MODE_STATIC)
                    .build();
                track.write(pcm, 0, pcm.length);
                tracks.put(name, track);
            } else {
                if (track.getPlayState() == AudioTrack.PLAYSTATE_PLAYING) {
                    track.stop();
                }
                track.reloadStaticData();
            }
            track.setVolume(gain);
            track.play();
            played++;
            last = name;
        } catch (Throwable e) {
            Log.w(TAG, "vr sound: " + name + " could not play", e);
        }
    }
}
