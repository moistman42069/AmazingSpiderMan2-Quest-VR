// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.moistman42069.tasm2revr.vr;

import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PorterDuff;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.os.BatteryManager;
import android.util.Log;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * Spider-Man's phone's own screen (the port's, in the game's process), as the owner's GameCube Spider-Man 2 VR phone
 * works: a lock screen, then Home and its apps, in TASM2's dark look with red and blue (all of it original: drawn in
 * code, no logo, no game art). 1280 x 720 (landscape: the phone stays as it is in his hand; the game's 16:9 menu fills
 * the same glass). src/native/vr/tasm2vr.cpp drives it on the game's GL thread: open (out of the hip, locked), wake
 * (raised and looked at), input each frame (the other hand's finger or pointer on the glass, the holding hand's stick
 * and A/B), render (the picture onto the phone's glass, phone.h PhoneRenderer), close (put away: it keeps its app).
 * Apps: GAME (the game's own menu on the glass: map, skills, suits, options), MUSIC (PhoneMusic: the player's songs,
 * shuffle, repeat), STATUS (what the port knows), CAMERA (a look through the lens: the game's picture under this one,
 * never saved), CONTROLS (assets/vr/controls.txt), HINTS (assets/vr/hints.txt, when the build has it), SETTINGS (a few
 * VR options, saved as the launcher saves them, and the VR menu), VR MENU. Nothing here may throw into the game.
 */
public final class PhoneUi {
    static final int WIDTH = 1280, HEIGHT = 720;

    // input's nav bits (as InGameOptions')
    static final int UP = 1, DOWN = 2, LEFT = 4, RIGHT = 8, ACTIVATE = 16, BACK = 32;
    // input's answer
    static final int REDRAW = 1, CLICK = 2, CLOSE = 4, GAME = 8, VR_MENU = 16, SETTINGS_CHANGED = 32, CAMERA = 64,
        SHUTTER = 128;

    static final int APP_HOME = 1, APP_GAME = 2, APP_MUSIC = 3, APP_STATUS = 4, APP_CAMERA = 5, APP_CONTROLS = 6,
        APP_HINTS = 7, APP_SETTINGS = 8, APP_VR_MENU = 9;
    private static final String[] APP_NAMES = {"lock", "home", "game", "music", "status", "camera", "controls", "hints",
        "settings", "vr menu"};
    private static final String[] APP_LABELS = {"", "Home", "Game", "Music", "Status", "Camera", "Controls", "Hints",
        "Settings", "VR menu"};

    // what a hit does
    private static final int A_APP = 1, A_HOME = 2, A_TOGGLE = 3, A_NEXT = 4, A_PREV = 5, A_SHUFFLE = 6, A_REPEAT = 7,
        A_VOL_DOWN = 8, A_VOL_UP = 9, A_TRACK = 10, A_ALLOW = 11, A_RESCAN = 12, A_SHUTTER = 13, A_LESS = 14, A_MORE = 15,
        A_ROW = 16, A_NOW_PLAYING = 17;

    private static final String TAG = "TASM2VR";

    // TASM2's look: near-black blue, its red, a cool blue
    private static final int INK = Color.rgb(238, 240, 245);
    private static final int DIM = Color.rgb(150, 158, 174);
    private static final int RED = Color.rgb(214, 44, 52);
    private static final int RED_DARK = Color.rgb(110, 14, 22);
    private static final int BLUE = Color.rgb(58, 128, 232);
    private static final int PANEL = Color.argb(215, 16, 20, 30);
    private static final int CHIP = Color.argb(255, 38, 46, 62);
    private static final int AMBER = Color.rgb(240, 186, 70);

    private static final class Hit {
        final RectF box;
        final int action, arg;
        final boolean list;  // a row of a scrolling list (the stick past its end scrolls it)

        Hit(RectF box, int action, int arg, boolean list) {
            this.box = box;
            this.action = action;
            this.arg = arg;
            this.list = list;
        }
    }

    /** A line of controls.txt / hints.txt laid out: a heading, a two-column row or a paragraph. */
    private static final class Item {
        final int kind;  // 0 heading, 1 row, 2 paragraph
        final String a, b;
        List<String> lines = new ArrayList<>();
        float height;

        Item(int kind, String a, String b) {
            this.kind = kind;
            this.a = a;
            this.b = b;
        }
    }

    private static Bitmap bitmap;
    private static Canvas canvas;
    private static final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private static final Path path = new Path();
    private static final List<Hit> hits = new ArrayList<>();
    private static Config config;
    private static boolean locked = true;
    private static int app = APP_HOME;
    private static int homeFocus = 0;           // the tile chosen on Home
    private static int focusAction = -1, focusArg = -1;  // the hit the stick has chosen (kept across redraws)
    private static final Map<Integer, Float> scroll = new HashMap<>();
    private static RectF scrollBox;             // this picture's scrolling part (a finger drawn up or down moves it)
    private static float scrollMax;
    private static boolean wasPress, dragging;
    private static float pressX, pressY, pressScroll, lastX, lastY;
    private static Hit pressHit;
    private static boolean dirty = true;
    private static long lastDrawn, flashFrom = -1;
    private static String note = "";
    private static long noteUntil;
    private static final Map<String, String> status = new HashMap<>();
    private static List<Item> controls, hintItems;
    private static boolean hintsChecked;
    private static boolean hasHints;
    private static int battery = -1;
    private static boolean charging;
    private static long batteryAt;
    private static long taps, opens, outs;
    private static int settingsRow = 0;

    private PhoneUi() {}

    private static Context context() {
        return GameHooks.app;
    }

    // ---------------------------------------------------------------- what the port calls

    /** Out of the hip: locked (the lock screen) until it is raised and looked at. False: no context yet. */
    public static boolean open() {
        try {
            Context c = context();
            if (c == null) {
                return false;
            }
            if (config == null) {
                config = new Config(c);
            } else {
                config.reload();
            }
            PhoneMusic.setVolume(musicVolume());
            PhoneMusic.start();
            locked = true;
            wasPress = true;  // (a finger already on it is no tap)
            dragging = false;
            pressHit = null;
            outs++;
            dirty = true;
            return true;
        } catch (Throwable e) {
            Log.e(TAG, "the phone could not come out", e);
            return false;
        }
    }

    /** Raised and looked at (or tapped): the app it was on when put away (Home the first time). */
    public static void wake() {
        try {
            if (!locked) {
                return;
            }
            locked = false;
            if (app == APP_GAME || app == APP_VR_MENU) {
                app = APP_HOME;
            }
            focusAction = focusArg = -1;
            wasPress = true;
            dirty = true;
            VrSound.play("unlock", 0.55f);
        } catch (Throwable e) {
            Log.e(TAG, "the phone could not wake", e);
        }
    }

    /** Put away: it locks, and keeps its app for next time. */
    public static void close() {
        try {
            locked = true;
            dragging = false;
            pressHit = null;
            flashFrom = -1;
            dirty = true;
        } catch (Throwable ignored) {
            // nothing to do
        }
    }

    /** The game's menu closed on the glass (its B at its top, or it closed itself): Home again. */
    public static void gameClosed(boolean opened) {
        try {
            app = APP_HOME;
            homeFocus = Math.max(0, tiles().indexOf(APP_GAME));
            focusAction = focusArg = -1;
            if (!opened) {
                note("The game's menu cannot open here.");
                VrSound.play("error", 0.5f);
            } else {
                VrSound.play("back", 0.45f);
            }
            dirty = true;
        } catch (Throwable ignored) {
            // Home on the next picture
        }
    }

    /** What the port knows (key, tab, value; a line each): the Status app shows it. */
    public static void status(String lines) {
        try {
            if (lines == null) {
                return;
            }
            for (String l : lines.split("\n")) {
                int tab = l.indexOf('\t');
                if (tab > 0) {
                    status.put(l.substring(0, tab), l.substring(tab + 1));
                }
            }
            if (app == APP_STATUS && !locked) {
                dirty = true;
            }
        } catch (Throwable ignored) {
            // the last values stay
        }
    }

    /** The VR options changed in the headset's VR menu: the music's volume again. */
    public static void optionsChanged() {
        try {
            if (config != null) {
                config.reload();
                PhoneMusic.setVolume(musicVolume());
                dirty = true;
            }
        } catch (Throwable ignored) {
            // the next open reads them
        }
    }

    /** For the log's 10 s line. */
    public static String summary() {
        try {
            return "on " + (locked ? "the lock screen" : APP_NAMES[app]) + " (" + outs + " times out, " + taps + " taps, "
                + opens + " apps opened); music: " + PhoneMusic.summary() + "; sounds played: " + VrSound.summary();
        } catch (Throwable e) {
            return "(no summary: " + e + ")";
        }
    }

    /**
     * A frame: the finger or pointer at (u, v) on the glass (0..1 from its top left) when `hover`, touching (`press`),
     * and the holding hand's stick and buttons pressed this frame (`nav`). Returns REDRAW, CLICK, CLOSE, GAME, VR_MENU,
     * SETTINGS_CHANGED, CAMERA (the camera app is up: the game's picture goes under this one) and SHUTTER bits.
     */
    public static int input(float u, float v, boolean hover, boolean press, int nav) {
        try {
            return handle(u, v, hover, press, nav);
        } catch (Throwable e) {
            Log.e(TAG, "the phone's input failed", e);
            app = APP_HOME;
            dirty = true;
            return REDRAW;
        }
    }

    /** The picture into `out` (WIDTH x HEIGHT RGBA, premultiplied, the top row first). False: not drawn. */
    public static boolean render(ByteBuffer out) {
        try {
            if (out == null || out.capacity() < WIDTH * HEIGHT * 4 || config == null) {
                return false;
            }
            if (bitmap == null) {
                bitmap = Bitmap.createBitmap(WIDTH, HEIGHT, Bitmap.Config.ARGB_8888);
                canvas = new Canvas(bitmap);
            }
            draw();
            dirty = false;
            lastDrawn = System.currentTimeMillis();
            out.rewind();
            bitmap.copyPixelsToBuffer(out);
            return true;
        } catch (Throwable e) {
            Log.e(TAG, "the phone could not be drawn", e);
            return false;
        }
    }

    // ---------------------------------------------------------------- input

    private static int handle(float u, float v, boolean hover, boolean press, int nav) {
        int out = 0;
        long now = System.currentTimeMillis();
        if (locked) {
            wasPress = press;
            return out | (dirty || now - lastDrawn > 1000 ? REDRAW : 0);
        }
        float x = u * WIDTH, y = v * HEIGHT;
        // the finger (or the pointer's trigger) on the glass
        if (press && hover && !wasPress) {
            pressX = lastX = x;
            pressY = lastY = y;
            pressHit = hitAt(x, y);
            dragging = false;
            pressScroll = scrollOf(app);
            out |= REDRAW;
        } else if (press && wasPress && pressHit != null || press && wasPress && scrollBox != null) {
            if (hover) {
                lastX = x;
                lastY = y;
            }
            if (scrollBox != null && scrollBox.contains(pressX, pressY) && Math.abs(lastY - pressY) > 18) {
                dragging = true;
                focusAction = focusArg = -1;  // (the stick's choice would pull the list back to its row)
                float s = Math.max(0, Math.min(scrollMax, pressScroll - (lastY - pressY)));
                if (Math.abs(s - scrollOf(app)) >= 2) {
                    scroll.put(app, s);
                    out |= REDRAW;
                }
            }
        } else if (!press && wasPress) {
            Hit h = pressHit;
            pressHit = null;
            if (h != null && !dragging && Math.abs(lastX - pressX) < 40 && Math.abs(lastY - pressY) < 40) {
                taps++;
                out |= activate(h) | CLICK;
            }
            dragging = false;
            out |= REDRAW;
        }
        wasPress = press;
        // the holding hand's stick and buttons
        if (nav != 0) {
            out |= navigate(nav);
        }
        if (app == APP_CAMERA) {
            out |= CAMERA;
            if (flashFrom >= 0) {
                if (now - flashFrom > 320) {
                    flashFrom = -1;
                }
                out |= REDRAW;
            }
        }
        boolean noteShown = now < noteUntil;
        // (a page of fixed text only for its clock: each drawing is a picture to upload on the game's own thread)
        boolean still = app == APP_CONTROLS || app == APP_HINTS || app == APP_SETTINGS;
        long period = app == APP_MUSIC && PhoneMusic.playing ? 500 : still ? 10000 : 1000;
        if (dirty || now - lastDrawn > period || (!noteShown && !note.isEmpty())) {
            if (!noteShown) {
                note = "";
            }
            out |= REDRAW;
        }
        return out;
    }

    private static int navigate(int nav) {
        int out = REDRAW | CLICK;
        if ((nav & BACK) != 0) {
            if (app == APP_HOME) {
                return out | CLOSE;
            }
            goHome();
            return out;
        }
        if ((nav & ACTIVATE) != 0) {
            Hit h = focused();
            if (h == null && app == APP_HOME) {
                List<Integer> t = tiles();
                return out | openApp(t.get(Math.min(homeFocus, t.size() - 1)));
            }
            return h != null ? out | activate(h) : out;
        }
        int dir = (nav & UP) != 0 ? UP : (nav & DOWN) != 0 ? DOWN : (nav & LEFT) != 0 ? LEFT : (nav & RIGHT) != 0 ? RIGHT : 0;
        if (dir == 0) {
            return out;
        }
        if (app == APP_CONTROLS || app == APP_HINTS) {
            // the text scrolls
            if (dir == UP || dir == DOWN) {
                scroll.put(app, Math.max(0, Math.min(scrollMax, scrollOf(app) + (dir == DOWN ? 90 : -90))));
            }
            return out;
        }
        if (app == APP_HOME) {
            List<Integer> t = tiles();
            int cols = 4, n = t.size();
            int i = Math.min(homeFocus, n - 1);
            if (dir == LEFT) {
                i = Math.max(0, i - 1);
            } else if (dir == RIGHT) {
                i = Math.min(n - 1, i + 1);
            } else if (dir == UP) {
                i = i >= cols ? i - cols : i;
            } else if (i + cols < n) {
                i += cols;
            } else if (i < cols && n > cols) {
                i = n - 1;
            }
            homeFocus = i;
            return out;
        }
        Hit from = focused();
        if (from == null) {
            // the first thing after Home's chip
            for (Hit h : hits) {
                if (h.action != A_HOME) {
                    setFocus(h);
                    return out;
                }
            }
            return out;
        }
        Hit best = null;
        float bestScore = Float.MAX_VALUE;
        float fx = from.box.centerX(), fy = from.box.centerY();
        for (Hit h : hits) {
            if (h == from) {
                continue;
            }
            float dx = h.box.centerX() - fx, dy = h.box.centerY() - fy;
            float along = dir == RIGHT ? dx : dir == LEFT ? -dx : dir == DOWN ? dy : -dy;
            float across = dir == RIGHT || dir == LEFT ? Math.abs(dy) : Math.abs(dx);
            if (along <= 4) {
                continue;
            }
            float score = along + across * 2.5f;
            if (score < bestScore) {
                bestScore = score;
                best = h;
            }
        }
        if (from.list && (dir == UP || dir == DOWN) && (best == null || !best.list)
                && (dir == DOWN ? scrollOf(app) < scrollMax : scrollOf(app) > 0)) {
            // past the list's end on screen: it scrolls a row, the chosen row moves with it
            float before = scrollOf(app);
            float s = Math.max(0, Math.min(scrollMax, before + (dir == DOWN ? 60 : -60)));
            scroll.put(app, s);
            if (s != before) {
                focusAction = from.action;
                focusArg = from.arg + (dir == DOWN ? 1 : -1);
            }
            return out;
        }
        if (best != null) {
            setFocus(best);
        }
        return out;
    }

    private static void setFocus(Hit h) {
        focusAction = h.action;
        focusArg = h.arg;
    }

    private static Hit focused() {
        for (Hit h : hits) {
            if (h.action == focusAction && h.arg == focusArg) {
                return h;
            }
        }
        return null;
    }

    private static Hit hitAt(float x, float y) {
        for (int i = hits.size() - 1; i >= 0; i--) {
            Hit h = hits.get(i);
            if (h.box.contains(x, y)) {
                return h;
            }
        }
        return null;
    }

    private static float scrollOf(int a) {
        Float s = scroll.get(a);
        return s == null ? 0 : s;
    }

    private static void goHome() {
        if (app != APP_HOME) {
            homeFocus = Math.max(0, tiles().indexOf(app));
            app = APP_HOME;
            focusAction = focusArg = -1;
            dirty = true;
            VrSound.play("back", 0.45f);
        }
    }

    private static int openApp(int a) {
        if (a == APP_GAME) {
            app = APP_GAME;
            opens++;
            VrSound.play("open", 0.5f);
            dirty = true;
            return GAME;
        }
        if (a == APP_VR_MENU) {
            VrSound.play("open", 0.5f);
            return VR_MENU;
        }
        app = a;
        opens++;
        focusAction = focusArg = -1;
        dirty = true;
        VrSound.play("open", 0.5f);
        if (a == APP_MUSIC) {
            PhoneMusic.rescan();
        }
        return 0;
    }

    private static int activate(Hit h) {
        switch (h.action) {
            case A_APP:
                homeFocus = Math.max(0, tiles().indexOf(h.arg));
                return openApp(h.arg);
            case A_HOME:
                goHome();
                return 0;
            case A_NOW_PLAYING:
                return openApp(APP_MUSIC);
            case A_TOGGLE:
                VrSound.play("tap", 0.4f);
                if (PhoneMusic.tracks.isEmpty()) {
                    note("No songs yet: see where to put them.");
                }
                PhoneMusic.toggle();
                return 0;
            case A_NEXT:
                VrSound.play("tap", 0.4f);
                PhoneMusic.next();
                return 0;
            case A_PREV:
                VrSound.play("tap", 0.4f);
                PhoneMusic.previous();
                return 0;
            case A_SHUFFLE:
                VrSound.play("tap", 0.4f);
                PhoneMusic.setShuffle(!PhoneMusic.shuffle);
                note(PhoneMusic.shuffle ? "Shuffle off" : "Shuffle on: every song once before any again");
                return 0;
            case A_REPEAT: {
                VrSound.play("tap", 0.4f);
                int next = (PhoneMusic.repeat + 1) % 3;
                PhoneMusic.cycleRepeat();
                note(next == 0 ? "Repeat off: the music stops after the last song" : next == 1 ? "Repeat all"
                    : "Repeat this song");
                return 0;
            }
            case A_VOL_DOWN:
            case A_VOL_UP:
                VrSound.play("tap", 0.4f);
                return stepOption(Options.MUSIC_VOLUME, h.action == A_VOL_UP ? 1 : -1);
            case A_TRACK:
                VrSound.play("tap", 0.4f);
                PhoneMusic.play(h.arg);
                return 0;
            case A_ALLOW:
                VrSound.play("tap", 0.4f);
                PhoneMusic.askPermission();
                note("Answer Android's question; then Music reads the folder again.");
                return 0;
            case A_RESCAN:
                VrSound.play("tap", 0.4f);
                PhoneMusic.rescan();
                note("Reading the music folders again…");
                return 0;
            case A_SHUTTER:
                VrSound.play("shutter", 0.7f);
                flashFrom = System.currentTimeMillis();
                return SHUTTER;
            case A_LESS:
            case A_MORE: {
                settingsRow = h.arg;
                Options.Option o = settingOptions()[h.arg];
                VrSound.play("tap", 0.4f);
                return stepOption(o, h.action == A_MORE ? 1 : -1);
            }
            case A_ROW: {
                settingsRow = h.arg;
                Options.Option[] all = settingOptions();
                if (h.arg >= all.length) {
                    VrSound.play("open", 0.5f);
                    return VR_MENU;
                }
                VrSound.play("tap", 0.4f);
                return stepOption(all[h.arg], 1);
            }
            default:
                return 0;
        }
    }

    // ---------------------------------------------------------------- settings

    private static Options.Option[] settingOptions() {
        return new Options.Option[] {Options.MUSIC_VOLUME, Options.PHONE_WIDTH, Options.HAPTICS, Options.HINTS,
            Options.TURN, Options.VIGNETTE};
    }

    private static float musicVolume() {
        try {
            return Float.parseFloat(config.get(Options.MUSIC_VOLUME)) / 100f;
        } catch (Throwable e) {
            return 0.6f;
        }
    }

    /** One step of an option (choices go round), saved at once as the launcher saves it. */
    private static int stepOption(Options.Option o, int dir) {
        try {
            if (o.kind == Options.Kind.NUMBER) {
                config.step(o, dir);
            } else {
                int at = 0;
                String now = config.get(o);
                for (int i = 0; i < o.values.length; i++) {
                    if (o.values[i].equals(now)) {
                        at = i;
                    }
                }
                config.set(o, o.values[(at + dir + o.values.length) % o.values.length]);
            }
            if (o == Options.MUSIC_VOLUME) {
                PhoneMusic.setVolume(musicVolume());
            }
            Log.i(TAG, "phone settings: " + o.key + " = " + config.get(o));
            dirty = true;
            return SETTINGS_CHANGED;
        } catch (Throwable e) {
            note("Could not save that: " + e.getMessage());
            return 0;
        }
    }

    private static String shown(Options.Option o) {
        String v = config.get(o);
        if (o.kind == Options.Kind.NUMBER) {
            return o.unit.isEmpty() ? v : v + " " + o.unit;
        }
        for (int i = 0; i < o.values.length; i++) {
            if (o.values[i].equals(v)) {
                return o.names[i];
            }
        }
        return v;
    }

    private static void note(String text) {
        note = text;
        noteUntil = System.currentTimeMillis() + 3000;
        dirty = true;
    }

    // ---------------------------------------------------------------- the picture

    private static List<Integer> tiles() {
        List<Integer> t = new ArrayList<>();
        t.add(APP_GAME);
        t.add(APP_MUSIC);
        t.add(APP_STATUS);
        t.add(APP_CAMERA);
        t.add(APP_CONTROLS);
        if (hints() != null && !hints().isEmpty()) {
            t.add(APP_HINTS);
        }
        t.add(APP_SETTINGS);
        t.add(APP_VR_MENU);
        return t;
    }

    private static void draw() {
        Canvas c = canvas;
        hits.clear();
        scrollBox = null;
        scrollMax = 0;
        c.drawColor(Color.TRANSPARENT, PorterDuff.Mode.CLEAR);
        paint.setShader(null);
        paint.setStyle(Paint.Style.FILL);
        if (locked) {
            drawLock(c);
            return;
        }
        switch (app) {
            case APP_MUSIC:
                wallpaper(c, 0.55f);
                header(c, "Music");
                drawMusic(c);
                break;
            case APP_STATUS:
                wallpaper(c, 0.6f);
                header(c, "Status");
                drawStatus(c);
                break;
            case APP_CAMERA:
                drawCamera(c);
                break;
            case APP_CONTROLS:
                wallpaper(c, 0.7f);
                header(c, "Controls");
                drawText(c, controls());
                break;
            case APP_HINTS:
                wallpaper(c, 0.7f);
                header(c, "Hints");
                List<Item> h = hints();
                drawText(c, h != null ? h : new ArrayList<Item>());
                break;
            case APP_SETTINGS:
                wallpaper(c, 0.65f);
                header(c, "Settings");
                drawSettings(c);
                break;
            case APP_GAME:
                wallpaper(c, 0.5f);
                statusBar(c, "");
                text(c, "Opening the game's menu…", WIDTH / 2f, 330, 44, INK, true, 1);
                text(c, "Map, skills, suits and the game's options, on this screen", WIDTH / 2f, 390, 28, DIM, false, 1);
                break;
            default:
                wallpaper(c, 0.0f);
                statusBar(c, "");
                drawHome(c);
                break;
        }
        drawNote(c);
        // the home bar
        paint.setColor(Color.argb(app == APP_CAMERA ? 200 : 150, 255, 255, 255));
        c.drawRoundRect(new RectF(WIDTH / 2f - 90, HEIGHT - 14, WIDTH / 2f + 90, HEIGHT - 8), 3, 3, paint);
    }

    // night blue into the game's red, a web's lines from the top right corner (drawn here, a plain pattern)
    private static void wallpaper(Canvas c, float dim) {
        paint.setShader(new LinearGradient(0, 0, WIDTH, HEIGHT, new int[] {Color.rgb(10, 16, 38), Color.rgb(22, 18, 48),
            Color.rgb(70, 10, 22)}, new float[] {0f, 0.55f, 1f}, Shader.TileMode.CLAMP));
        c.drawRect(0, 0, WIDTH, HEIGHT, paint);
        paint.setShader(null);
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(2f);
        paint.setColor(Color.argb(36, 255, 255, 255));
        float cx = WIDTH + 40, cy = -40;
        int spokes = 9;
        for (int i = 0; i <= spokes; i++) {
            double a = Math.PI / 2 + Math.PI / 2 * i / spokes;
            c.drawLine(cx, cy, cx + (float) Math.cos(a) * 1100, cy + (float) Math.sin(a) * 1100, paint);
        }
        for (int r = 1; r <= 7; r++) {
            float rad = r * 135f;
            path.reset();
            for (int i = 0; i <= spokes; i++) {
                double a = Math.PI / 2 + Math.PI / 2 * i / spokes;
                float sag = i == 0 || i == spokes ? 1f : 0.93f;  // each thread sags between the spokes
                float px = cx + (float) Math.cos(a) * rad, py = cy + (float) Math.sin(a) * rad;
                if (i == 0) {
                    path.moveTo(px, py);
                } else {
                    double am = Math.PI / 2 + Math.PI / 2 * (i - 0.5) / spokes;
                    path.quadTo(cx + (float) Math.cos(am) * rad * sag, cy + (float) Math.sin(am) * rad * sag, px, py);
                }
            }
            c.drawPath(path, paint);
        }
        paint.setStyle(Paint.Style.FILL);
        if (dim > 0) {
            paint.setColor(Color.argb((int) (dim * 200), 8, 10, 16));
            c.drawRect(0, 0, WIDTH, HEIGHT, paint);
        }
    }

    private static void statusBar(Canvas c, String title) {
        long now = System.currentTimeMillis();
        text(c, clock(now), 28, 34, 26, INK, true, 0);
        if (!title.isEmpty()) {
            text(c, title, WIDTH / 2f, 34, 24, DIM, false, 1);
        }
        // the battery (the headset's own)
        Context ctx = context();
        if (ctx != null && now - batteryAt > 60000) {
            batteryAt = now;
            try {
                Intent b = ctx.registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
                if (b != null) {
                    int level = b.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
                    int scale = b.getIntExtra(BatteryManager.EXTRA_SCALE, 100);
                    int st = b.getIntExtra(BatteryManager.EXTRA_STATUS, -1);
                    battery = level >= 0 && scale > 0 ? level * 100 / scale : -1;
                    charging = st == BatteryManager.BATTERY_STATUS_CHARGING || st == BatteryManager.BATTERY_STATUS_FULL;
                }
            } catch (Throwable ignored) {
                // no battery look
            }
        }
        float right = WIDTH - 28;
        RectF cell = new RectF(right - 52, 14, right - 6, 38);
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(2.5f);
        paint.setColor(INK);
        c.drawRoundRect(cell, 5, 5, paint);
        paint.setStyle(Paint.Style.FILL);
        c.drawRect(right - 5, 21, right - 1, 31, paint);
        float level = battery >= 0 ? battery / 100f : 0.7f;
        paint.setColor(level < 0.2f ? RED : charging ? Color.rgb(90, 210, 120) : INK);
        c.drawRoundRect(new RectF(cell.left + 4, cell.top + 4, cell.left + 4 + (cell.width() - 8) * level, cell.bottom - 4),
            2, 2, paint);
        if (battery >= 0) {
            text(c, battery + "%", right - 62, 34, 24, INK, false, 2);
        }
        if (PhoneMusic.playing) {
            noteGlyph(c, right - 150, 26, 0.55f, INK);
        }
    }

    private static void header(Canvas c, String title) {
        statusBar(c, "");
        RectF back = new RectF(20, 54, 186, 110);
        boolean chosen = focusAction == A_HOME;
        paint.setColor(pressHit != null && pressHit.action == A_HOME ? BLUE : CHIP);
        c.drawRoundRect(back, 26, 26, paint);
        if (chosen) {
            outline(c, back, 26, BLUE);
        }
        text(c, "‹ Home", back.centerX(), back.centerY() + 10, 28, INK, true, 1);
        hits.add(new Hit(back, A_HOME, 0, false));
        text(c, title, 212, 96, 42, INK, true, 0);
        paint.setColor(RED);
        c.drawRect(212, 108, 212 + Math.min(260, paint.measureText(title) + 40), 112, paint);
    }

    private static void drawLock(Canvas c) {
        wallpaper(c, 0.1f);
        statusBar(c, "");
        long now = System.currentTimeMillis();
        paint.setTypeface(Typeface.create("sans-serif-light", Typeface.NORMAL));
        paint.setTextSize(176);
        paint.setColor(INK);
        c.drawText(clock(now), 84, 330, paint);
        paint.setTypeface(Typeface.DEFAULT);
        text(c, new SimpleDateFormat("EEEE, MMMM d", Locale.getDefault()).format(new Date(now)), 92, 392, 36, INK, false, 0);
        List<PhoneMusic.Track> t = PhoneMusic.tracks;
        int cur = PhoneMusic.current;
        if (cur >= 0 && cur < t.size()) {
            RectF card = new RectF(700, 214, 1220, 360);
            paint.setColor(PANEL);
            c.drawRoundRect(card, 28, 28, paint);
            art(c, new RectF(card.left + 20, card.top + 20, card.left + 126, card.top + 126), t.get(cur).title);
            text(c, ellipsize(t.get(cur).title, 34, 340), card.left + 146, card.top + 64, 34, INK, true, 0);
            text(c, PhoneMusic.playing ? "Playing" : "Paused", card.left + 146, card.top + 108, 26, DIM, false, 0);
        }
        // a padlock and how it opens
        float lx = WIDTH / 2f, ly = 596;
        paint.setColor(INK);
        c.drawRoundRect(new RectF(lx - 22, ly - 10, lx + 22, ly + 24), 6, 6, paint);
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(5);
        c.drawArc(new RectF(lx - 14, ly - 36, lx + 14, ly - 4), 180, 180, false, paint);
        paint.setStyle(Paint.Style.FILL);
        text(c, "Raise it and look at it, or tap it, to unlock", WIDTH / 2f, 668, 28, INK, false, 1);
    }

    private static void drawHome(Canvas c) {
        List<Integer> t = tiles();
        int cols = 4;
        float tile = 150, gapX = 86, x0 = (WIDTH - (cols * tile + (cols - 1) * gapX)) / 2f, y0 = 78, pitch = 236;
        homeFocus = Math.min(homeFocus, t.size() - 1);
        for (int i = 0; i < t.size(); i++) {
            int a = t.get(i);
            float x = x0 + (i % cols) * (tile + gapX), y = y0 + (i / cols) * pitch;
            RectF box = new RectF(x, y, x + tile, y + tile);
            boolean pressed = pressHit != null && pressHit.action == A_APP && pressHit.arg == a;
            appIcon(c, a, box, pressed);
            if (i == homeFocus) {
                outline(c, new RectF(box.left - 7, box.top - 7, box.right + 7, box.bottom + 7), 40, INK);
            }
            text(c, APP_LABELS[a], box.centerX(), box.bottom + 40, 28, INK, i == homeFocus, 1);
            hits.add(new Hit(new RectF(box.left - 20, box.top - 10, box.right + 20, box.bottom + 52), A_APP, a, false));
        }
        // what plays
        List<PhoneMusic.Track> tr = PhoneMusic.tracks;
        int cur = PhoneMusic.current;
        if (cur >= 0 && cur < tr.size()) {
            RectF bar = new RectF(250, 572, 1030, 650);
            paint.setColor(PANEL);
            c.drawRoundRect(bar, 39, 39, paint);
            hits.add(new Hit(new RectF(bar.left, bar.top, bar.right - 100, bar.bottom), A_NOW_PLAYING, 0, false));
            noteGlyph(c, bar.left + 46, bar.centerY(), 0.8f, RED);
            text(c, ellipsize(tr.get(cur).title, 28, 560), bar.left + 90, bar.centerY() + 10, 28, INK, true, 0);
            RectF play = new RectF(bar.right - 86, bar.top + 7, bar.right - 22, bar.bottom - 7);
            paint.setColor(RED);
            c.drawOval(play, paint);
            playPauseGlyph(c, play, PhoneMusic.playing);
            hits.add(new Hit(play, A_TOGGLE, 0, false));
        } else {
            text(c, "Stick: choose · A: open · B: put it away · or tap with your other hand",
                WIDTH / 2f, 626, 24, DIM, false, 1);
        }
    }

    private static void appIcon(Canvas c, int a, RectF box, boolean pressed) {
        int top, bottom;
        switch (a) {
            case APP_GAME:
                top = Color.rgb(214, 44, 52);
                bottom = Color.rgb(112, 14, 24);
                break;
            case APP_MUSIC:
                top = Color.rgb(52, 116, 224);
                bottom = Color.rgb(22, 52, 128);
                break;
            case APP_STATUS:
                top = Color.rgb(30, 160, 142);
                bottom = Color.rgb(12, 78, 70);
                break;
            case APP_CAMERA:
                top = Color.rgb(84, 92, 110);
                bottom = Color.rgb(34, 38, 48);
                break;
            case APP_CONTROLS:
                top = Color.rgb(96, 82, 214);
                bottom = Color.rgb(44, 36, 112);
                break;
            case APP_HINTS:
                top = Color.rgb(232, 168, 52);
                bottom = Color.rgb(140, 88, 16);
                break;
            case APP_SETTINGS:
                top = Color.rgb(98, 110, 130);
                bottom = Color.rgb(44, 50, 64);
                break;
            default:
                top = Color.rgb(166, 48, 112);
                bottom = Color.rgb(78, 20, 56);
                break;
        }
        paint.setShader(new LinearGradient(box.left, box.top, box.left, box.bottom, top, bottom, Shader.TileMode.CLAMP));
        c.drawRoundRect(box, 36, 36, paint);
        paint.setShader(null);
        if (pressed) {
            paint.setColor(Color.argb(90, 255, 255, 255));
            c.drawRoundRect(box, 36, 36, paint);
        }
        float cx = box.centerX(), cy = box.centerY(), s = box.width() / 150f;
        paint.setColor(Color.WHITE);
        paint.setStrokeCap(Paint.Cap.ROUND);
        switch (a) {
            case APP_GAME:
                for (int i = 0; i < 4; i++) {
                    float x = cx + (i % 2 == 0 ? -34 : 6) * s, y = cy + (i < 2 ? -34 : 6) * s;
                    c.drawRoundRect(new RectF(x, y, x + 28 * s, y + 28 * s), 7 * s, 7 * s, paint);
                }
                break;
            case APP_MUSIC:
                noteGlyph(c, cx, cy, 1.6f * s, Color.WHITE);
                break;
            case APP_STATUS:
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(8 * s);
                path.reset();
                path.moveTo(cx - 48 * s, cy + 4 * s);
                path.lineTo(cx - 20 * s, cy + 4 * s);
                path.lineTo(cx - 8 * s, cy - 30 * s);
                path.lineTo(cx + 8 * s, cy + 32 * s);
                path.lineTo(cx + 20 * s, cy + 4 * s);
                path.lineTo(cx + 48 * s, cy + 4 * s);
                c.drawPath(path, paint);
                paint.setStyle(Paint.Style.FILL);
                break;
            case APP_CAMERA:
                c.drawRoundRect(new RectF(cx - 46 * s, cy - 26 * s, cx + 46 * s, cy + 34 * s), 12 * s, 12 * s, paint);
                c.drawRoundRect(new RectF(cx - 18 * s, cy - 38 * s, cx + 18 * s, cy - 20 * s), 5 * s, 5 * s, paint);
                paint.setColor(Color.rgb(34, 38, 48));
                c.drawCircle(cx, cy + 4 * s, 20 * s, paint);
                paint.setColor(Color.WHITE);
                c.drawCircle(cx, cy + 4 * s, 11 * s, paint);
                break;
            case APP_CONTROLS:
                c.drawRoundRect(new RectF(cx - 52 * s, cy - 24 * s, cx + 52 * s, cy + 26 * s), 24 * s, 24 * s, paint);
                paint.setColor(Color.rgb(44, 36, 112));
                c.drawCircle(cx - 26 * s, cy, 9 * s, paint);
                c.drawCircle(cx + 22 * s, cy - 8 * s, 6 * s, paint);
                c.drawCircle(cx + 34 * s, cy + 6 * s, 6 * s, paint);
                paint.setColor(Color.WHITE);
                break;
            case APP_HINTS:
                c.drawCircle(cx, cy - 10 * s, 30 * s, paint);
                c.drawRoundRect(new RectF(cx - 16 * s, cy + 14 * s, cx + 16 * s, cy + 40 * s), 5 * s, 5 * s, paint);
                paint.setColor(Color.rgb(140, 88, 16));
                c.drawRect(cx - 16 * s, cy + 24 * s, cx + 16 * s, cy + 28 * s, paint);
                paint.setColor(Color.WHITE);
                break;
            case APP_SETTINGS:
                for (int i = 0; i < 8; i++) {
                    c.save();
                    c.rotate(i * 45f, cx, cy);
                    c.drawRoundRect(new RectF(cx - 9 * s, cy - 46 * s, cx + 9 * s, cy - 26 * s), 3 * s, 3 * s, paint);
                    c.restore();
                }
                c.drawCircle(cx, cy, 32 * s, paint);
                paint.setColor(Color.rgb(44, 50, 64));
                c.drawCircle(cx, cy, 13 * s, paint);
                paint.setColor(Color.WHITE);
                break;
            default:  // the VR menu: a headset
                c.drawRoundRect(new RectF(cx - 50 * s, cy - 26 * s, cx + 50 * s, cy + 28 * s), 20 * s, 20 * s, paint);
                paint.setColor(Color.rgb(78, 20, 56));
                c.drawCircle(cx - 22 * s, cy + 2 * s, 13 * s, paint);
                c.drawCircle(cx + 22 * s, cy + 2 * s, 13 * s, paint);
                paint.setColor(Color.WHITE);
                break;
        }
    }

    private static void noteGlyph(Canvas c, float cx, float cy, float s, int color) {
        paint.setColor(color);
        c.drawOval(new RectF(cx - 30 * s, cy + 8 * s, cx - 8 * s, cy + 26 * s), paint);
        c.drawOval(new RectF(cx + 6 * s, cy + 2 * s, cx + 28 * s, cy + 20 * s), paint);
        c.drawRect(cx - 12 * s, cy - 28 * s, cx - 7 * s, cy + 17 * s, paint);
        c.drawRect(cx + 23 * s, cy - 34 * s, cx + 28 * s, cy + 11 * s, paint);
        path.reset();
        path.moveTo(cx - 12 * s, cy - 28 * s);
        path.lineTo(cx + 28 * s, cy - 34 * s);
        path.lineTo(cx + 28 * s, cy - 24 * s);
        path.lineTo(cx - 12 * s, cy - 18 * s);
        path.close();
        c.drawPath(path, paint);
    }

    private static void playPauseGlyph(Canvas c, RectF b, boolean playing) {
        float cx = b.centerX(), cy = b.centerY(), r = b.width() * 0.2f;
        paint.setColor(Color.WHITE);
        if (playing) {
            c.drawRect(cx - r * 0.9f, cy - r, cx - r * 0.3f, cy + r, paint);
            c.drawRect(cx + r * 0.3f, cy - r, cx + r * 0.9f, cy + r, paint);
        } else {
            path.reset();
            path.moveTo(cx - r * 0.7f, cy - r * 1.1f);
            path.lineTo(cx + r * 1.1f, cy);
            path.lineTo(cx - r * 0.7f, cy + r * 1.1f);
            path.close();
            c.drawPath(path, paint);
        }
    }

    // a song's own picture: a disc in a colour from its name, with a web's rings (drawn here)
    private static void art(Canvas c, RectF box, String title) {
        int h = title == null ? 0 : title.hashCode();
        float hue = ((h & 0x7fffffff) % 360);
        int base = Color.HSVToColor(new float[] {hue, 0.65f, 0.55f});
        int dark = Color.HSVToColor(new float[] {(hue + 40) % 360, 0.7f, 0.18f});
        paint.setShader(new LinearGradient(box.left, box.top, box.right, box.bottom, base, dark, Shader.TileMode.CLAMP));
        c.drawRoundRect(box, box.width() * 0.12f, box.width() * 0.12f, paint);
        paint.setShader(null);
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(Math.max(1.5f, box.width() / 90f));
        paint.setColor(Color.argb(90, 255, 255, 255));
        float cx = box.centerX(), cy = box.centerY(), r = box.width() * 0.42f;
        for (int i = 1; i <= 4; i++) {
            c.drawCircle(cx, cy, r * i / 4f, paint);
        }
        for (int i = 0; i < 8; i++) {
            double a = Math.PI * i / 4;
            c.drawLine(cx, cy, cx + (float) Math.cos(a) * r, cy + (float) Math.sin(a) * r, paint);
        }
        paint.setStyle(Paint.Style.FILL);
    }

    private static void drawMusic(Canvas c) {
        List<PhoneMusic.Track> t = PhoneMusic.tracks;
        int cur = PhoneMusic.current;
        boolean has = cur >= 0 && cur < t.size();
        // the left: what plays
        RectF left = new RectF(20, 126, 640, 700);
        paint.setColor(PANEL);
        c.drawRoundRect(left, 28, 28, paint);
        String title = has ? t.get(cur).title : t.isEmpty() ? "No songs yet" : "Nothing playing";
        art(c, new RectF(44, 150, 244, 350), has ? title : "");
        text(c, ellipsize(title, 34, 360), 266, 196, 34, INK, true, 0);
        text(c, has ? "Song " + (cur + 1) + " of " + t.size() : t.size() + " songs", 266, 238, 26, DIM, false, 0);
        text(c, PhoneMusic.playing ? "Playing" : has ? "Paused" : "", 266, 278, 26, PhoneMusic.playing ? RED : DIM, true, 0);
        // the song's place
        float bx0 = 44, bx1 = 616, by = 380;
        paint.setColor(Color.argb(90, 255, 255, 255));
        c.drawRoundRect(new RectF(bx0, by, bx1, by + 8), 4, 4, paint);
        int pos = PhoneMusic.positionMs, dur = PhoneMusic.durationMs;
        float f = dur > 0 ? Math.max(0, Math.min(1, pos / (float) dur)) : 0;
        paint.setColor(RED);
        c.drawRoundRect(new RectF(bx0, by, bx0 + (bx1 - bx0) * f, by + 8), 4, 4, paint);
        c.drawCircle(bx0 + (bx1 - bx0) * f, by + 4, 11, paint);
        text(c, time(pos), bx0, by + 44, 24, DIM, false, 0);
        text(c, dur > 0 ? time(dur) : "--:--", bx1, by + 44, 24, DIM, false, 2);
        // shuffle, previous, play/pause, next, repeat
        float cy = 500;
        button(c, new RectF(44, cy - 40, 124, cy + 40), A_SHUFFLE, 0, PhoneMusic.shuffle);
        shuffleGlyph(c, 84, cy, PhoneMusic.shuffle ? Color.WHITE : DIM);
        button(c, new RectF(150, cy - 40, 230, cy + 40), A_PREV, 0, false);
        skipGlyph(c, 190, cy, false);
        RectF play = new RectF(262, cy - 54, 370, cy + 54);
        paint.setColor(pressHit != null && pressHit.action == A_TOGGLE ? Color.rgb(240, 80, 86) : RED);
        c.drawOval(play, paint);
        if (focusAction == A_TOGGLE) {
            outlineOval(c, play, INK);
        }
        playPauseGlyph(c, play, PhoneMusic.playing);
        hits.add(new Hit(play, A_TOGGLE, 0, false));
        button(c, new RectF(402, cy - 40, 482, cy + 40), A_NEXT, 0, false);
        skipGlyph(c, 442, cy, true);
        button(c, new RectF(508, cy - 40, 588, cy + 40), A_REPEAT, 0, PhoneMusic.repeat != 0);
        repeatGlyph(c, 548, cy, PhoneMusic.repeat);
        // the volume
        float vy = 626;
        text(c, "Volume", 44, vy + 10, 26, DIM, false, 0);
        button(c, new RectF(160, vy - 32, 224, vy + 32), A_VOL_DOWN, 0, false);
        text(c, "−", 192, vy + 12, 36, INK, true, 1);
        float vol = PhoneMusic.volume;
        paint.setColor(Color.argb(90, 255, 255, 255));
        c.drawRoundRect(new RectF(246, vy - 4, 486, vy + 4), 4, 4, paint);
        paint.setColor(BLUE);
        c.drawRoundRect(new RectF(246, vy - 4, 246 + 240 * vol, vy + 4), 4, 4, paint);
        button(c, new RectF(508, vy - 32, 572, vy + 32), A_VOL_UP, 0, false);
        text(c, "+", 540, vy + 12, 36, INK, true, 1);
        text(c, Math.round(vol * 100) + " %", 616, vy + 10, 24, DIM, false, 2);

        // the right: the songs
        RectF right = new RectF(660, 126, 1260, 700);
        paint.setColor(PANEL);
        c.drawRoundRect(right, 28, 28, paint);
        text(c, "Songs", 690, 176, 30, INK, true, 0);
        RectF again = new RectF(1060, 142, 1236, 192);
        button(c, again, A_RESCAN, 0, false);
        text(c, "Look again", again.centerX(), again.centerY() + 9, 24, INK, false, 1);
        if (t.isEmpty()) {
            float y = 240;
            y = wrap(c, "Put your songs (MP3, M4A, OGG, FLAC, WAV…) in " + PhoneMusic.PUBLIC_FOLDER
                + " with the headset's Files app or a PC over USB, then Look again.", 690, y, 540, 26, INK, 5);
            y = wrap(c, "Or, with no question asked: " + PhoneMusic.OWN_FOLDER + ".", 690, y + 10, 540, 19, DIM, 3);
            if (!PhoneMusic.hasPermission()) {
                RectF allow = new RectF(690, Math.min(600, y + 16), 980, Math.min(600, y + 16) + 64);
                paint.setColor(pressHit != null && pressHit.action == A_ALLOW ? Color.rgb(240, 80, 86) : RED);
                c.drawRoundRect(allow, 32, 32, paint);
                if (focusAction == A_ALLOW) {
                    outline(c, allow, 32, INK);
                }
                text(c, "Allow access", allow.centerX(), allow.centerY() + 10, 28, INK, true, 1);
                hits.add(new Hit(allow, A_ALLOW, 0, false));
            }
            if (!PhoneMusic.error.isEmpty()) {
                text(c, ellipsize(PhoneMusic.error, 22, 540), 690, 684, 22, AMBER, false, 0);
            }
            return;
        }
        float top = 206, bottom = 690, rowH = 60;
        RectF box = new RectF(right.left + 8, top, right.right - 8, bottom);
        float s = Math.max(0, Math.min(scrollOf(APP_MUSIC), Math.max(0, t.size() * rowH - (bottom - top))));
        // the chosen row kept in sight
        if (focusAction == A_TRACK) {
            float ry = focusArg * rowH;
            if (ry < s) {
                s = ry;
            } else if (ry + rowH > s + (bottom - top)) {
                s = ry + rowH - (bottom - top);
            }
        }
        scroll.put(APP_MUSIC, s);
        scrollBox = box;
        scrollMax = Math.max(0, t.size() * rowH - (bottom - top));
        c.save();
        c.clipRect(box);
        int first = (int) (s / rowH);
        for (int i = first; i < t.size() && i * rowH - s < bottom - top; i++) {
            float y = top + i * rowH - s;
            RectF row = new RectF(box.left, y + 3, box.right, y + rowH - 3);
            boolean isCur = i == cur, chosen = focusAction == A_TRACK && focusArg == i;
            paint.setColor(isCur ? Color.argb(200, 150, 24, 34) : pressHit != null && pressHit.action == A_TRACK
                && pressHit.arg == i ? Color.argb(160, 58, 128, 232) : i % 2 == 0 ? Color.argb(60, 255, 255, 255) : 0);
            c.drawRoundRect(row, 14, 14, paint);
            if (chosen) {
                outline(c, row, 14, BLUE);
            }
            if (isCur && PhoneMusic.playing) {
                noteGlyph(c, row.left + 30, row.centerY(), 0.45f, INK);
            } else {
                text(c, String.valueOf(i + 1), row.left + 30, row.centerY() + 9, 22, DIM, false, 1);
            }
            text(c, ellipsize(t.get(i).title, 26, row.width() - 80), row.left + 62, row.centerY() + 9, 26, INK, isCur, 0);
            if (y >= top - 1 && y + rowH <= bottom + 1) {
                hits.add(new Hit(row, A_TRACK, i, true));
            }
        }
        c.restore();
        scrollBar(c, box, s, t.size() * rowH);
    }

    private static void button(Canvas c, RectF b, int action, int arg, boolean on) {
        boolean pressed = pressHit != null && pressHit.action == action && pressHit.arg == arg;
        paint.setColor(pressed ? BLUE : on ? Color.argb(255, 60, 72, 96) : CHIP);
        c.drawRoundRect(b, Math.min(b.height(), b.width()) / 2f, Math.min(b.height(), b.width()) / 2f, paint);
        if (focusAction == action && focusArg == arg) {
            outline(c, b, Math.min(b.height(), b.width()) / 2f, BLUE);
        }
        hits.add(new Hit(b, action, arg, false));
    }

    private static void skipGlyph(Canvas c, float cx, float cy, boolean forward) {
        paint.setColor(INK);
        float d = forward ? 1 : -1;
        for (int k = 0; k < 2; k++) {
            float ox = (k == 0 ? -10 : 8) * d;
            path.reset();
            path.moveTo(cx + ox - 9 * d, cy - 14);
            path.lineTo(cx + ox + 9 * d, cy);
            path.lineTo(cx + ox - 9 * d, cy + 14);
            path.close();
            c.drawPath(path, paint);
        }
        c.drawRect(forward ? cx + 17 : cx - 21, cy - 14, forward ? cx + 21 : cx - 17, cy + 14, paint);
    }

    private static void shuffleGlyph(Canvas c, float cx, float cy, int color) {
        paint.setColor(color);
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(4.5f);
        path.reset();
        path.moveTo(cx - 22, cy - 12);
        path.cubicTo(cx - 4, cy - 12, cx + 2, cy + 12, cx + 18, cy + 12);
        path.moveTo(cx - 22, cy + 12);
        path.cubicTo(cx - 4, cy + 12, cx + 2, cy - 12, cx + 18, cy - 12);
        c.drawPath(path, paint);
        paint.setStyle(Paint.Style.FILL);
        for (int k = -1; k <= 1; k += 2) {
            path.reset();
            path.moveTo(cx + 26, cy + 12 * k);
            path.lineTo(cx + 15, cy + 12 * k - 7);
            path.lineTo(cx + 15, cy + 12 * k + 7);
            path.close();
            c.drawPath(path, paint);
        }
    }

    private static void repeatGlyph(Canvas c, float cx, float cy, int mode) {
        paint.setColor(mode == 0 ? DIM : Color.WHITE);
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(4.5f);
        c.drawRoundRect(new RectF(cx - 22, cy - 13, cx + 22, cy + 13), 12, 12, paint);
        paint.setStyle(Paint.Style.FILL);
        path.reset();
        path.moveTo(cx + 4, cy - 21);
        path.lineTo(cx + 14, cy - 13);
        path.lineTo(cx + 4, cy - 5);
        path.close();
        c.drawPath(path, paint);
        if (mode == 2) {
            paint.setColor(RED);
            c.drawCircle(cx + 22, cy + 13, 11, paint);
            text(c, "1", cx + 22, cy + 21, 18, Color.WHITE, true, 1);
        }
    }

    private static void drawStatus(Canvas c) {
        long now = System.currentTimeMillis();
        String[][] cells = {
            {"Time", clock(now)},
            {"View", value("view", "—")},
            {"Doing", value("doing", "—")},
            {"Speed", speed()},
            {"Height", height()},
            {"Frame rate", value("fps", "—") + (status.containsKey("fps") ? " fps" : "")},
            {"The game", value("game", "—")},
            {"Played", played()},
            {"Headset battery", battery >= 0 ? battery + " %" + (charging ? " (charging)" : "") : "—"},
        };
        float w = 392, h = 170, gap = 18, x0 = (WIDTH - 3 * w - 2 * gap) / 2f, y0 = 130;
        for (int i = 0; i < cells.length; i++) {
            float x = x0 + (i % 3) * (w + gap), y = y0 + (i / 3) * (h + gap);
            RectF box = new RectF(x, y, x + w, y + h);
            paint.setColor(PANEL);
            c.drawRoundRect(box, 24, 24, paint);
            paint.setColor(i % 2 == 0 ? RED : BLUE);
            c.drawRoundRect(new RectF(x, y + 20, x + 6, y + h - 20), 3, 3, paint);
            text(c, cells[i][0], x + 28, y + 50, 24, DIM, false, 0);
            text(c, ellipsize(cells[i][1], 44, w - 50), x + 28, y + 118, 44, INK, true, 0);
        }
    }

    private static String value(String key, String fallback) {
        String v = status.get(key);
        return v == null || v.isEmpty() ? fallback : v;
    }

    private static String speed() {
        try {
            float ms = Float.parseFloat(status.get("speed"));
            return String.format(Locale.ROOT, "%.0f km/h", ms * 3.6f);
        } catch (Throwable e) {
            return "—";
        }
    }

    private static String height() {
        try {
            float m = Float.parseFloat(status.get("height"));
            return String.format(Locale.ROOT, "%.0f m", m);
        } catch (Throwable e) {
            return "—";
        }
    }

    private static String played() {
        try {
            int s = (int) Float.parseFloat(status.get("played"));
            return s >= 3600 ? String.format(Locale.ROOT, "%d h %02d min", s / 3600, (s / 60) % 60)
                : String.format(Locale.ROOT, "%d min", s / 60);
        } catch (Throwable e) {
            return "—";
        }
    }

    private static void drawCamera(Canvas c) {
        // the middle clear: the game's picture shows through (the port puts it under this one)
        paint.setColor(Color.argb(150, 0, 0, 0));
        c.drawRect(0, 0, WIDTH, 120, paint);
        statusBar(c, "");
        RectF back = new RectF(20, 54, 186, 110);
        paint.setColor(pressHit != null && pressHit.action == A_HOME ? BLUE : CHIP);
        c.drawRoundRect(back, 26, 26, paint);
        if (focusAction == A_HOME) {
            outline(c, back, 26, BLUE);
        }
        text(c, "‹ Home", back.centerX(), back.centerY() + 10, 28, INK, true, 1);
        hits.add(new Hit(back, A_HOME, 0, false));
        text(c, "Camera", 212, 96, 42, INK, true, 0);
        text(c, "A look through the lens: nothing is saved", WIDTH - 40, 96, 24, DIM, false, 2);
        // thirds and corners
        paint.setColor(Color.argb(60, 255, 255, 255));
        for (int i = 1; i < 3; i++) {
            c.drawRect(WIDTH * i / 3f - 1, 120, WIDTH * i / 3f + 1, HEIGHT, paint);
            c.drawRect(0, 120 + (HEIGHT - 120) * i / 3f - 1, WIDTH, 120 + (HEIGHT - 120) * i / 3f + 1, paint);
        }
        paint.setColor(Color.argb(200, 255, 255, 255));
        float m = 40, l = 50, th = 5;
        float[][] corners = {{m, 140}, {WIDTH - m, 140}, {m, HEIGHT - m}, {WIDTH - m, HEIGHT - m}};
        for (float[] k : corners) {
            float sx = k[0] < WIDTH / 2f ? 1 : -1, sy = k[1] < HEIGHT / 2f ? 1 : -1;
            c.drawRect(Math.min(k[0], k[0] + sx * l), k[1] - (sy > 0 ? 0 : th), Math.max(k[0], k[0] + sx * l),
                k[1] + (sy > 0 ? th : 0), paint);
            c.drawRect(k[0] - (sx > 0 ? 0 : th), Math.min(k[1], k[1] + sy * l), k[0] + (sx > 0 ? th : 0),
                Math.max(k[1], k[1] + sy * l), paint);
        }
        // the shutter
        RectF shutter = new RectF(WIDTH - 170, HEIGHT / 2f - 10, WIDTH - 60, HEIGHT / 2f + 100);
        paint.setColor(Color.argb(120, 0, 0, 0));
        c.drawOval(shutter, paint);
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(7);
        paint.setColor(Color.WHITE);
        c.drawOval(new RectF(shutter.left + 6, shutter.top + 6, shutter.right - 6, shutter.bottom - 6), paint);
        paint.setStyle(Paint.Style.FILL);
        boolean pressed = pressHit != null && pressHit.action == A_SHUTTER;
        paint.setColor(pressed ? Color.rgb(200, 200, 200) : Color.WHITE);
        c.drawOval(new RectF(shutter.left + 18, shutter.top + 18, shutter.right - 18, shutter.bottom - 18), paint);
        if (focusAction == A_SHUTTER) {
            outlineOval(c, shutter, BLUE);
        }
        hits.add(new Hit(shutter, A_SHUTTER, 0, false));
        if (flashFrom >= 0) {
            float k = 1f - Math.min(1f, (System.currentTimeMillis() - flashFrom) / 320f);
            paint.setColor(Color.argb((int) (k * 230), 255, 255, 255));
            c.drawRect(0, 0, WIDTH, HEIGHT, paint);
        }
    }

    private static void drawSettings(Canvas c) {
        Options.Option[] all = settingOptions();
        float top = 132, rowH = 72;
        for (int i = 0; i <= all.length; i++) {
            float y = top + i * rowH;
            RectF row = new RectF(20, y + 4, WIDTH - 20, y + rowH - 4);
            boolean chosen = focusAction == A_ROW && focusArg == i || (focusAction == A_LESS || focusAction == A_MORE)
                && focusArg == i;
            paint.setColor(chosen ? Color.argb(235, 40, 50, 70) : PANEL);
            c.drawRoundRect(row, 18, 18, paint);
            if (chosen) {
                outline(c, row, 18, BLUE);
            }
            if (i == all.length) {
                text(c, "Open the VR menu (every option, in front of you)", row.centerX(), row.centerY() + 10, 28, INK,
                    true, 1);
                hits.add(new Hit(row, A_ROW, i, false));
                continue;
            }
            Options.Option o = all[i];
            text(c, o.label, row.left + 26, row.centerY() + 10, 28, INK, false, 0);
            RectF less = new RectF(row.right - 380, row.top + 8, row.right - 316, row.bottom - 8);
            RectF more = new RectF(row.right - 76, row.top + 8, row.right - 12, row.bottom - 8);
            hits.add(new Hit(new RectF(row.left, row.top, less.left - 4, row.bottom), A_ROW, i, false));
            button(c, less, A_LESS, i, false);
            text(c, "◀", less.centerX(), less.centerY() + 9, 24, INK, false, 1);
            button(c, more, A_MORE, i, false);
            text(c, "▶", more.centerX(), more.centerY() + 9, 24, INK, false, 1);
            text(c, ellipsize(shown(o), 28, 220), (less.right + more.left) / 2f, row.centerY() + 10, 28, INK, true, 1);
        }
        text(c, "Saved at once, as in the launcher's Options. The view (first or third person) is in the VR menu.",
            WIDTH / 2f, 690, 22, DIM, false, 1);
    }

    // controls.txt and hints.txt: "## Heading", "What | How", or a paragraph
    private static void drawText(Canvas c, List<Item> items) {
        float top = 124, bottom = 700, left = 36, width = WIDTH - 2 * left - 20, colA = 380;
        RectF box = new RectF(left - 16, top, WIDTH - 20, bottom);
        paint.setColor(PANEL);
        c.drawRoundRect(box, 24, 24, paint);
        float total = 16;
        for (Item it : items) {
            if (it.height <= 0) {
                layout(it, width, colA);
            }
            total += it.height;
        }
        float s = Math.max(0, Math.min(scrollOf(app), Math.max(0, total - (bottom - top))));
        scroll.put(app, s);
        scrollBox = box;
        scrollMax = Math.max(0, total - (bottom - top));
        c.save();
        c.clipRect(box);
        float y = top + 16 - s;
        int stripe = 0;
        for (Item it : items) {
            if (y + it.height >= top && y <= bottom) {
                if (it.kind == 0) {
                    stripe = 0;
                    text(c, it.a, left, y + 44, 30, Color.rgb(240, 96, 100), true, 0);
                } else if (it.kind == 1) {
                    if (stripe % 2 == 0) {
                        paint.setColor(Color.argb(24, 255, 255, 255));
                        c.drawRoundRect(new RectF(left - 8, y + 2, left + width + 8, y + it.height - 2), 10, 10, paint);
                    }
                    text(c, ellipsize(it.a, 26, colA - 20), left, y + 36, 26, INK, true, 0);
                    float ly = y + 36;
                    for (String l : it.lines) {
                        text(c, l, left + colA, ly, 24, DIM, false, 0);
                        ly += 32;
                    }
                } else {
                    float ly = y + 34;
                    for (String l : it.lines) {
                        text(c, l, left, ly, 24, INK, false, 0);
                        ly += 32;
                    }
                }
            }
            if (it.kind == 1) {
                stripe++;
            }
            y += it.height;
        }
        c.restore();
        scrollBar(c, box, s, total);
        if (items.isEmpty()) {
            text(c, "Nothing here in this build.", WIDTH / 2f, 400, 28, DIM, false, 1);
        }
    }

    private static void layout(Item it, float width, float colA) {
        if (it.kind == 0) {
            it.height = 64;
            return;
        }
        paint.setTextSize(24);
        paint.setTypeface(Typeface.DEFAULT);
        it.lines = lines(it.kind == 1 ? it.b : it.a, it.kind == 1 ? width - colA : width);
        it.height = Math.max(1, it.lines.size()) * 32 + 16;
    }

    private static List<Item> controls() {
        if (controls == null) {
            controls = parse(readAsset("controls.txt"));
        }
        return controls;
    }

    private static List<Item> hints() {
        if (!hintsChecked) {
            hintsChecked = true;
            String text = readAsset("hints.txt");
            hasHints = text != null;
            hintItems = text != null ? parse(text) : null;
        }
        return hasHints ? hintItems : null;
    }

    private static List<Item> parse(String text) {
        List<Item> out = new ArrayList<>();
        if (text == null) {
            return out;
        }
        for (String raw : text.split("\n")) {
            String line = raw.trim();
            if (line.isEmpty() || line.startsWith("#!")) {
                continue;
            }
            if (line.startsWith("## ")) {
                out.add(new Item(0, line.substring(3).trim(), ""));
                continue;
            }
            if (line.startsWith("# ")) {
                out.add(new Item(0, line.substring(2).trim(), ""));
                continue;
            }
            int bar = line.indexOf('|');
            if (bar > 0) {
                out.add(new Item(1, line.substring(0, bar).trim(), line.substring(bar + 1).trim()));
            } else {
                out.add(new Item(2, line, ""));
            }
        }
        return out;
    }

    private static String readAsset(String name) {
        Context c = context();
        if (c == null) {
            return null;
        }
        StringBuilder out = new StringBuilder();
        try (BufferedReader in = new BufferedReader(new InputStreamReader(c.getAssets().open("vr/" + name),
            StandardCharsets.UTF_8))) {
            for (String line = in.readLine(); line != null; line = in.readLine()) {
                out.append(line).append('\n');
            }
        } catch (IOException e) {
            return null;
        }
        return out.toString();
    }

    private static void scrollBar(Canvas c, RectF box, float s, float total) {
        float view = box.height();
        if (total <= view) {
            return;
        }
        float h = Math.max(40, view * view / total);
        float y = box.top + (view - h) * (s / (total - view));
        paint.setColor(Color.argb(140, 255, 255, 255));
        c.drawRoundRect(new RectF(box.right - 12, y + 6, box.right - 5, y + h - 6), 4, 4, paint);
    }

    private static void drawNote(Canvas c) {
        if (note.isEmpty() || System.currentTimeMillis() >= noteUntil) {
            return;
        }
        paint.setTextSize(26);
        paint.setTypeface(Typeface.DEFAULT);
        float w = Math.min(WIDTH - 80, paint.measureText(note) + 60);
        RectF box = new RectF((WIDTH - w) / 2f, HEIGHT - 96, (WIDTH + w) / 2f, HEIGHT - 36);
        paint.setColor(Color.argb(240, 30, 34, 46));
        c.drawRoundRect(box, 30, 30, paint);
        paint.setColor(RED);
        c.drawRoundRect(new RectF(box.left, box.top, box.left + 8, box.bottom), 4, 4, paint);
        text(c, ellipsize(note, 26, w - 50), box.centerX(), box.centerY() + 9, 26, INK, false, 1);
    }

    // ---------------------------------------------------------------- small helpers

    /** Text at x (align 0 left, 1 centre, 2 right), baseline y. */
    private static void text(Canvas c, String s, float x, float y, float size, int color, boolean bold, int align) {
        paint.setTextSize(size);
        paint.setTypeface(bold ? Typeface.DEFAULT_BOLD : Typeface.DEFAULT);
        paint.setColor(color);
        float w = paint.measureText(s);
        c.drawText(s, align == 1 ? x - w / 2f : align == 2 ? x - w : x, y, paint);
    }

    private static String ellipsize(String s, float size, float width) {
        paint.setTextSize(size);
        if (paint.measureText(s) <= width) {
            return s;
        }
        int n = paint.breakText(s, true, width - paint.measureText("…"), null);
        return s.substring(0, Math.max(0, n)) + "…";
    }

    private static float wrap(Canvas c, String s, float x, float y, float width, float size, int color, int max) {
        paint.setTextSize(size);
        paint.setTypeface(Typeface.DEFAULT);
        List<String> ls = lines(s, width);
        for (int i = 0; i < ls.size() && i < max; i++) {
            text(c, ls.get(i), x, y, size, color, false, 0);
            y += size * 1.35f;
        }
        return y;
    }

    private static List<String> lines(String text, float width) {
        List<String> out = new ArrayList<>();
        StringBuilder line = new StringBuilder();
        for (String word : text.split(" ")) {
            String next = line.length() == 0 ? word : line + " " + word;
            if (paint.measureText(next) > width && line.length() > 0) {
                out.add(line.toString());
                line.setLength(0);
                line.append(word);
            } else {
                line.setLength(0);
                line.append(next);
            }
        }
        if (line.length() > 0) {
            out.add(line.toString());
        }
        return out;
    }

    private static void outline(Canvas c, RectF box, float r, int color) {
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(4);
        paint.setColor(color);
        c.drawRoundRect(box, r, r, paint);
        paint.setStyle(Paint.Style.FILL);
    }

    private static void outlineOval(Canvas c, RectF box, int color) {
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(4);
        paint.setColor(color);
        c.drawOval(new RectF(box.left - 6, box.top - 6, box.right + 6, box.bottom + 6), paint);
        paint.setStyle(Paint.Style.FILL);
    }

    private static String clock(long now) {
        Context c = context();
        boolean h24 = c == null || android.text.format.DateFormat.is24HourFormat(c);
        return new SimpleDateFormat(h24 ? "H:mm" : "h:mm", Locale.getDefault()).format(new Date(now));
    }

    private static String time(int ms) {
        int s = Math.max(0, ms / 1000);
        return String.format(Locale.ROOT, "%d:%02d", s / 60, s % 60);
    }
}
