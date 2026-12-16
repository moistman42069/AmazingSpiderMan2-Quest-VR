// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.moistman42069.tasm2revr.vr;

import android.Manifest;
import android.app.Activity;
import android.app.Application;
import android.content.Context;
import android.content.pm.PackageManager;
import android.media.AudioAttributes;
import android.media.MediaPlayer;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Log;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStreamReader;
import java.io.OutputStreamWriter;
import java.io.Writer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Comparator;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;

/**
 * The phone's music player (as the owner's GameCube Spider-Man 2 VR's PhoneMusic.kt): the player's own songs from
 * <ul>
 * <li>Internal storage/Music/TASM2 Quest VR (any file manager on the headset, or a PC over USB, puts them there; the
 * game asks once for access to it: the phone's Music app has an Allow button), and</li>
 * <li>the app's own Music folder, Android/data/io.github.moistman42069.tasm2revr/files/Music (no permission needed: a PC
 * over USB or SideQuest reaches it),</li>
 * </ul>
 * with play/pause, next/previous, shuffle (MusicQueue: every song once before any again), repeat (off/all/one) and the
 * volume (the option "Music volume", music_volume, 0-100). It keeps playing with the phone away; it pauses while the game
 * is paused (the headset off, the app left) and goes on after; it stops when the game quits. Shuffle, repeat and the
 * last song are kept in files/phone_music.txt. No audio focus is asked for: the songs mix with the game's own sound.
 * Every command runs on the player's own thread; the phone reads the state from volatile fields (never waits).
 */
final class PhoneMusic {
    private static final String TAG = "TASM2VR";
    static final String FOLDER_NAME = "TASM2 Quest VR";
    static final String PUBLIC_FOLDER = "Internal storage/Music/" + FOLDER_NAME;
    static final String OWN_FOLDER = "Android/data/io.github.moistman42069.tasm2revr/files/Music";
    private static final String STATE_FILE = "phone_music.txt";
    private static final Set<String> EXTENSIONS = new HashSet<>(Arrays.asList("mp3", "m4a", "aac", "ogg", "oga", "opus",
        "flac", "wav", "mid", "3gp", "mka", "webm"));
    static final int REQUEST_CODE = 4207;

    static final class Track {
        final File file;
        final String title;

        Track(File file, String title) {
            this.file = file;
            this.title = title;
        }
    }

    private static HandlerThread thread;
    private static Handler handler;
    private static final MusicQueue queue = new MusicQueue(System.nanoTime());
    private static MediaPlayer player;
    private static boolean prepared;

    // read by the phone from its thread (the game's), written on the player's
    static volatile List<Track> tracks = Collections.emptyList();
    static volatile int current = -1;
    static volatile boolean playing;
    static volatile boolean shuffle;
    static volatile int repeat = MusicQueue.REPEAT_ALL;
    static volatile int positionMs, durationMs;
    static volatile boolean scanned;
    static volatile String error = "";
    static volatile float volume = 0.6f;
    private static volatile boolean pausedByApp;
    private static volatile boolean appPaused, held;  // the app paused; the game held (the Quest menu up)
    private static int failed;  // songs in a row that could not be played (the player's thread)
    private static volatile String lastTitle = "";
    private static volatile boolean started;
    private static volatile long playedCount;

    private PhoneMusic() {}

    private static Context context() {
        return GameHooks.app;
    }

    private static synchronized Handler handler() {
        if (handler == null) {
            thread = new HandlerThread("tasm2vr-music");
            thread.start();
            handler = new Handler(thread.getLooper());
        }
        return handler;
    }

    private static void post(final Runnable r) {
        try {
            handler().post(new Runnable() {
                @Override
                public void run() {
                    try {
                        r.run();
                    } catch (Throwable e) {
                        error = e.getMessage() == null ? e.getClass().getSimpleName() : e.getMessage();
                        Log.w(TAG, "phone music: " + error, e);
                    }
                }
            });
        } catch (Throwable e) {
            Log.w(TAG, "phone music: a command was lost", e);
        }
    }

    // ---- what the phone calls (any thread; they return at once)

    /** The phone came out (or Music opened): the first time, the saved choices read and the folders read. */
    static void start() {
        if (started) {
            return;
        }
        started = true;
        post(new Runnable() {
            @Override
            public void run() {
                load();
                watchApp();
                scanNow();
            }
        });
    }

    static void rescan() {
        post(new Runnable() {
            @Override
            public void run() {
                scanNow();
            }
        });
    }

    static void toggle() {
        post(new Runnable() {
            @Override
            public void run() {
                toggleNow();
            }
        });
    }

    static void next() {
        post(new Runnable() {
            @Override
            public void run() {
                playTrack(queue.next(false));
            }
        });
    }

    static void previous() {
        post(new Runnable() {
            @Override
            public void run() {
                // as a phone: a few seconds into a song, previous starts it again
                if (player != null && prepared && positionMs > 3000) {
                    player.seekTo(0);
                    positionMs = 0;
                    return;
                }
                playTrack(queue.previous());
            }
        });
    }

    static void play(final int index) {
        post(new Runnable() {
            @Override
            public void run() {
                if (index >= 0 && index < tracks.size()) {
                    playTrack(queue.choose(index));
                }
            }
        });
    }

    static void setShuffle(final boolean on) {
        post(new Runnable() {
            @Override
            public void run() {
                queue.setShuffle(on);
                shuffle = queue.shuffle();
                save();
            }
        });
    }

    static void cycleRepeat() {
        post(new Runnable() {
            @Override
            public void run() {
                repeat = queue.cycleRepeat();
                save();
            }
        });
    }

    /** 0..1 (the option music_volume / 100). */
    static void setVolume(final float v) {
        volume = Math.max(0f, Math.min(1f, v));
        post(new Runnable() {
            @Override
            public void run() {
                if (player != null) {
                    player.setVolume(volume, volume);
                }
            }
        });
    }

    static boolean hasPermission() {
        Context c = context();
        if (c == null) {
            return false;
        }
        try {
            return c.checkCallingOrSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE)
                == PackageManager.PERMISSION_GRANTED;
        } catch (Throwable e) {
            return false;
        }
    }

    /** The Allow button: Android's own question, over the game (its answer is read by the next scan). */
    static void askPermission() {
        try {
            if (Build.VERSION.SDK_INT < 23) {
                return;
            }
            Class<?> revived = Class.forName("com.redmemories.asm2.Revived");
            java.lang.reflect.Field field = revived.getDeclaredField("game");  // (package-private: getField never finds it)
            field.setAccessible(true);
            final Activity a = (Activity) field.get(null);
            if (a == null) {
                error = "The game's window is not there to ask from";
                return;
            }
            a.runOnUiThread(new Runnable() {
                @Override
                public void run() {
                    try {
                        a.requestPermissions(new String[] {Manifest.permission.READ_EXTERNAL_STORAGE}, REQUEST_CODE);
                    } catch (Throwable e) {
                        error = "Could not ask for access: " + e.getMessage();
                    }
                }
            });
            GameHooks.log("phone: music: access to " + PUBLIC_FOLDER + " asked for");
        } catch (Throwable e) {
            error = "Could not ask for access: " + e.getMessage();
        }
    }

    /** For the log's 10 s line: the songs found and what plays. */
    static String summary() {
        List<Track> t = tracks;
        int cur = current;
        return t.size() + " songs" + (scanned ? "" : " (not read yet)") + (hasPermission() ? "" : ", no access to "
            + PUBLIC_FOLDER) + ", " + (playing ? "playing" : "not playing") + (cur >= 0 && cur < t.size() ? " \""
            + t.get(cur).title + "\"" : "") + ", shuffle " + (shuffle ? "on" : "off") + ", repeat "
            + (repeat == 0 ? "off" : repeat == 1 ? "all" : "one") + ", volume " + Math.round(volume * 100) + " %, "
            + playedCount + " started" + (error.isEmpty() ? "" : ", last error: " + error);
    }

    // ---- the player's thread

    private static List<File> folders() {
        List<File> out = new ArrayList<>();
        try {
            out.add(new File(Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_MUSIC), FOLDER_NAME));
        } catch (Throwable ignored) {
            // no shared storage
        }
        Context c = context();
        if (c != null) {
            try {
                File own = c.getExternalFilesDir(Environment.DIRECTORY_MUSIC);
                if (own != null) {
                    out.add(own);
                }
            } catch (Throwable ignored) {
                // none
            }
        }
        return out;
    }

    private static void scanNow() {
        List<Track> found = new ArrayList<>();
        for (File dir : folders()) {
            if (!dir.isDirectory()) {
                try {
                    dir.mkdirs();  // (the app's own always; the shared one where it may)
                } catch (Throwable ignored) {
                    // the player makes it
                }
            }
            collect(dir, 0, found);
        }
        Collections.sort(found, new Comparator<Track>() {
            @Override
            public int compare(Track a, Track b) {
                return a.title.compareToIgnoreCase(b.title);
            }
        });
        // the same song in both folders once
        List<Track> unique = new ArrayList<>();
        Set<String> seen = new HashSet<>();
        for (Track t : found) {
            String key = t.file.getName().toLowerCase(Locale.ROOT) + ":" + t.file.length();
            if (seen.add(key)) {
                unique.add(t);
            }
        }
        File playingFile = current >= 0 && current < tracks.size() ? tracks.get(current).file : null;
        int keep = -1;
        for (int i = 0; i < unique.size(); i++) {
            if (playingFile != null ? unique.get(i).file.equals(playingFile) : unique.get(i).title.equals(lastTitle)) {
                keep = i;
            }
        }
        // the same songs as before keep their order (a new shuffle at every look would repeat songs)
        boolean same = scanned && unique.size() == tracks.size();
        for (int i = 0; same && i < unique.size(); i++) {
            same = unique.get(i).file.equals(tracks.get(i).file);
        }
        if (!same) {
            tracks = unique;
            queue.setTracks(unique.size(), keep);
            current = queue.current();
        }
        scanned = true;
        if (unique.isEmpty()) {
            error = hasPermission() ? "" : "No access to " + PUBLIC_FOLDER + " yet";
        } else if (error.startsWith("No access")) {
            error = "";
        }
        GameHooks.log("phone: music: " + unique.size() + " songs in " + PUBLIC_FOLDER + " and " + OWN_FOLDER
            + (hasPermission() ? "" : " (no access to the first yet: only the app's own folder read)"));
    }

    private static void collect(File folder, int depth, List<Track> out) {
        File[] files;
        try {
            files = folder.listFiles();
        } catch (Throwable e) {
            return;
        }
        if (files == null) {
            return;
        }
        for (File f : files) {
            String name = f.getName();
            if (name.startsWith(".")) {
                continue;
            }
            if (f.isDirectory()) {
                if (depth < 2) {
                    collect(f, depth + 1, out);
                }
                continue;
            }
            int dot = name.lastIndexOf('.');
            if (dot > 0 && EXTENSIONS.contains(name.substring(dot + 1).toLowerCase(Locale.ROOT))) {
                out.add(new Track(f, name.substring(0, dot).replace('_', ' ')));
            }
        }
    }

    private static void playTrack(int index) {
        List<Track> t = tracks;
        if (index < 0 || index >= t.size()) {
            stopNow();
            current = queue.current();
            return;
        }
        final Track track = t.get(index);
        releasePlayer();
        MediaPlayer mp = new MediaPlayer();
        mp.setAudioAttributes(new AudioAttributes.Builder()
            .setUsage(AudioAttributes.USAGE_GAME)
            .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
            .build());
        try {
            mp.setDataSource(track.file.getAbsolutePath());
        } catch (Throwable e) {
            mp.release();
            playing = false;
            skipBroken("Can't open " + track.title);
            return;
        }
        mp.setVolume(volume, volume);
        mp.setOnPreparedListener(new MediaPlayer.OnPreparedListener() {
            @Override
            public void onPrepared(MediaPlayer p) {
                if (p != player) {
                    return;
                }
                prepared = true;
                durationMs = Math.max(0, p.getDuration());
                failed = 0;
                if (appPaused || held || pausedByApp) {
                    pausedByApp = true;  // (it starts when the game is back)
                    playing = false;
                    return;
                }
                p.start();
                playing = true;
                tick();
            }
        });
        mp.setOnCompletionListener(new MediaPlayer.OnCompletionListener() {
            @Override
            public void onCompletion(MediaPlayer p) {
                if (p != player) {
                    return;
                }
                playing = false;
                playTrack(queue.next(true));
            }
        });
        mp.setOnErrorListener(new MediaPlayer.OnErrorListener() {
            @Override
            public boolean onError(MediaPlayer p, int what, int extra) {
                if (p != player) {
                    return true;
                }
                playing = false;
                prepared = false;
                skipBroken("Can't play " + track.title + " (" + what + "/" + extra + ")");
                return true;
            }
        });
        player = mp;
        prepared = false;
        current = index;
        positionMs = 0;
        durationMs = 0;
        lastTitle = track.title;
        error = "";
        playedCount++;
        mp.prepareAsync();
        save();
    }

    // a song that cannot be played: on to the next one, until every song has failed in a row
    private static void skipBroken(String why) {
        GameHooks.log("phone: music: " + why);
        if (++failed < tracks.size()) {
            playTrack(queue.next(false));
        } else {
            failed = 0;
            error = why;
        }
    }

    // the song's place, four times a second while it plays (the phone never asks the player itself)
    private static void tick() {
        handler().postDelayed(new Runnable() {
            @Override
            public void run() {
                MediaPlayer p = player;
                if (p == null || !prepared) {
                    return;
                }
                try {
                    positionMs = p.getCurrentPosition();
                } catch (Throwable ignored) {
                    // between songs
                }
                if (playing) {
                    tick();
                }
            }
        }, 250);
    }

    private static void toggleNow() {
        MediaPlayer p = player;
        if (p == null || !prepared) {
            if (!scanned) {
                scanNow();
            }
            if (!tracks.isEmpty()) {
                playTrack(current >= 0 ? current : queue.start());
            }
            return;
        }
        if (p.isPlaying()) {
            p.pause();
            playing = false;
        } else {
            p.start();
            playing = true;
            tick();
        }
    }

    private static void stopNow() {
        releasePlayer();
        playing = false;
        positionMs = 0;
    }

    private static void releasePlayer() {
        MediaPlayer p = player;
        if (p == null) {
            return;
        }
        player = null;
        prepared = false;
        try {
            p.reset();
        } catch (Throwable ignored) {
            // released anyway
        }
        p.release();
    }

    /** The game held while the Quest menu is up, or going on again (VrSound.hold, from the game's thread). */
    static void hold(boolean on) {
        held = on;
        waitOrGoOn(on);
    }

    private static void waitOrGoOn(final boolean wait) {
        post(new Runnable() {
            @Override
            public void run() {
                MediaPlayer p = player;
                if (wait) {
                    if (p != null && prepared && p.isPlaying()) {
                        p.pause();
                        playing = false;
                        pausedByApp = true;
                    }
                    return;
                }
                if (appPaused || held) {
                    return;  // (the other one still waits)
                }
                if (pausedByApp && p != null && prepared) {
                    p.start();
                    playing = true;
                    tick();
                }
                pausedByApp = false;
                if (scanned && tracks.isEmpty()) {
                    scanNow();  // (back from Android's question: the folder may be open to us now)
                }
            }
        });
    }

    // the game paused (the headset off, the app left): the music waits; back: it goes on; the game quits: it stops
    private static void watchApp() {
        Context c = context();
        if (!(c instanceof Application)) {
            return;
        }
        ((Application) c).registerActivityLifecycleCallbacks(new Application.ActivityLifecycleCallbacks() {
            @Override
            public void onActivityPaused(Activity a) {
                appPaused = true;
                waitOrGoOn(true);
            }

            @Override
            public void onActivityResumed(Activity a) {
                appPaused = false;
                waitOrGoOn(false);
            }

            @Override
            public void onActivityDestroyed(Activity a) {
                if (a.isFinishing()) {
                    post(new Runnable() {
                        @Override
                        public void run() {
                            stopNow();
                        }
                    });
                    VrSound.release();
                }
            }

            @Override
            public void onActivityCreated(Activity a, Bundle b) {
            }

            @Override
            public void onActivityStarted(Activity a) {
            }

            @Override
            public void onActivityStopped(Activity a) {
            }

            @Override
            public void onActivitySaveInstanceState(Activity a, Bundle b) {
            }
        });
    }

    private static File stateFile() {
        Context c = context();
        return c == null ? null : new File(c.getFilesDir(), STATE_FILE);
    }

    private static void load() {
        File f = stateFile();
        if (f == null || !f.isFile()) {
            return;
        }
        try (BufferedReader in = new BufferedReader(new InputStreamReader(new FileInputStream(f), StandardCharsets.UTF_8))) {
            for (String line = in.readLine(); line != null; line = in.readLine()) {
                int eq = line.indexOf('=');
                if (eq <= 0) {
                    continue;
                }
                String k = line.substring(0, eq).trim(), v = line.substring(eq + 1).trim();
                if (k.equals("shuffle")) {
                    queue.setShuffle(v.equals("1"));
                } else if (k.equals("repeat")) {
                    try {
                        queue.setRepeat(Integer.parseInt(v));
                    } catch (NumberFormatException ignored) {
                        // all
                    }
                } else if (k.equals("last")) {
                    lastTitle = v;
                }
            }
        } catch (Throwable ignored) {
            // the defaults then
        }
        shuffle = queue.shuffle();
        repeat = queue.repeat();
    }

    private static void save() {
        File f = stateFile();
        if (f == null) {
            return;
        }
        File tmp = new File(f.getPath() + ".tmp");
        try (Writer out = new OutputStreamWriter(new FileOutputStream(tmp), StandardCharsets.UTF_8)) {
            out.write("# the phone's music player (TASM2 Quest VR)\nshuffle=" + (queue.shuffle() ? 1 : 0) + "\nrepeat="
                + queue.repeat() + "\nlast=" + lastTitle.replace('\n', ' ') + "\n");
        } catch (Throwable e) {
            return;
        }
        if (!tmp.renameTo(f)) {
            tmp.delete();
        }
    }
}
