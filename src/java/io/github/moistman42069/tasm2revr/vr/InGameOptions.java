// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.moistman42069.tasm2revr.vr;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.util.Log;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * The launcher's options in the headset, in the game's own process (":game"): the same pages, the same keys
 * (Options.ALL), saved the same way (Config), so the launcher and the game always agree. src/native/vr/tasm2vr.cpp
 * opens it (Menu held 1 s), sends it the pointer and the sticks each frame (input) and shows its picture on a quad
 * (render). All of it runs on the game's GL thread; nothing here may throw into the game (each entry catches).
 */
public final class InGameOptions {
    static final int WIDTH = 1280, HEIGHT = 920;

    // input's nav bits (one per press; the native side repeats a held stick)
    static final int UP = 1, DOWN = 2, LEFT = 4, RIGHT = 8, ACTIVATE = 16, BACK = 32, PAGE_PREV = 64, PAGE_NEXT = 128;
    // input's answer
    static final int REDRAW = 1, SETTINGS_CHANGED = 2, CLOSE = 4, CLICK = 8;

    private static final String TAG = "TASM2VR";
    private static final int ROW_H = 52, TOP = 72, TABS_H = 58, LIST_TOP = TOP + TABS_H + 10, HELP_H = 150,
        FOOT_H = 44;
    private static final int LIST_BOTTOM = HEIGHT - HELP_H - FOOT_H;
    private static final int PAD = 28;
    private static final int VALUE_W = 330;

    private static final int BG = Color.argb(238, 14, 17, 23);
    private static final int PANEL = Color.argb(255, 24, 29, 38);
    private static final int ACCENT = Color.rgb(214, 54, 58);
    private static final int BLUE = Color.rgb(64, 132, 230);
    private static final int TEXT = Color.rgb(236, 238, 242);
    private static final int DIM = Color.rgb(150, 158, 172);
    private static final int AMBER = Color.rgb(240, 186, 70);

    /** One thing the pointer can hit, as the last picture placed it. */
    private static final class Hit {
        final RectF box;
        final int kind;  // 0 tab, 1 row, 2 row's less, 3 row's more, 4 scroll up, 5 scroll down, 6 close
        final int index;

        Hit(RectF box, int kind, int index) {
            this.box = box;
            this.kind = kind;
            this.index = index;
        }
    }

    /** A row: an option, or one of the page's buttons. */
    private static final class Row {
        final Options.Option option;
        final int button;  // 0 none, 1 recommended, 2 save logs

        Row(Options.Option option, int button) {
            this.option = option;
            this.button = button;
        }
    }

    private static Bitmap bitmap;
    private static Canvas canvas;
    private static final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private static final List<Hit> hits = new ArrayList<>();
    private static Config config;
    private static int page;
    private static int row;      // -1 the page tabs
    private static int scroll;
    private static int hoverTab = -1, hoverZone = -1;
    private static boolean dirty = true;
    private static boolean wasPress;
    private static volatile String message = "";
    private static volatile long messageUntil;
    private static volatile boolean messageChanged;
    private static boolean messageShown;
    private static boolean changedSinceOpen;

    /**
     * 0.6.4 (the owner: the launcher's Controls and a Hints section in the headset too, "in case people miss
     * anything"): read-only pages after the option pages, from the same files the launcher shows (assets/vr/). The
     * options already have a page called Controls, so the list of every control is "All controls".
     */
    static final String[] TEXT_PAGES = {"All controls", "Hints"};
    private static final String[] TEXT_FILES = {"controls.txt", "hints.txt"};
    private static final int LINE_H = 33;
    private static final int TEXT_BOTTOM = HEIGHT - FOOT_H - 10;
    private static final Map<String, List<String[]>> textLines = new HashMap<>();
    private static String[] tabNames;

    /** Every tab: the option pages, then the read-only ones. */
    static String[] tabs() {
        if (tabNames == null) {
            String[] all = new String[Options.PAGES.length + TEXT_PAGES.length];
            System.arraycopy(Options.PAGES, 0, all, 0, Options.PAGES.length);
            System.arraycopy(TEXT_PAGES, 0, all, Options.PAGES.length, TEXT_PAGES.length);
            tabNames = all;
        }
        return tabNames;
    }

    private static int tabCount() {
        return Options.PAGES.length + TEXT_PAGES.length;
    }

    private static boolean onTextPage() {
        return page >= Options.PAGES.length;
    }

    /** Lines of a text page in the panel: what the page can show at once. */
    private static int textVisible() {
        return Math.max(1, (TEXT_BOTTOM - LIST_TOP) / LINE_H);
    }

    private InGameOptions() {}

    private static Context context() {
        return GameHooks.app;
    }

    /** Opened (Menu held): the options as saved now. False: no context yet (the game's activity not made). */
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
            row = rows().isEmpty() ? -1 : 0;
            scroll = 0;
            hoverTab = hoverZone = -1;
            wasPress = true;  // (a trigger still held as they open is not a click)
            changedSinceOpen = false;
            dirty = true;
            return true;
        } catch (Throwable e) {
            Log.e(TAG, "the VR options could not open", e);
            return false;
        }
    }

    /** Closed: its picture's memory given back. */
    public static void close() {
        try {
            if (changedSinceOpen) {
                Log.i(TAG, "vr options: closed (changes saved)");
            }
            bitmap = null;
            canvas = null;
        } catch (Throwable ignored) {
            // nothing to give back
        }
    }

    private static List<Row> rows() {
        List<Row> out = new ArrayList<>();
        if (onTextPage()) {
            return out;
        }
        String name = Options.PAGES[page];
        for (Options.Option o : Options.ALL) {
            if (o.page.equals(name)) {
                out.add(new Row(o, 0));
            }
        }
        if (Options.SUPPORT.equals(name)) {
            out.add(new Row(null, 2));
        } else {
            out.add(new Row(null, 1));
        }
        return out;
    }

    /**
     * A frame's input: the pointer at (u, v) on the picture (0..1 from its top left) when `hover`, its trigger `press`
     * (held), and the stick and buttons pressed this frame (`nav`). Returns REDRAW, SETTINGS_CHANGED, CLOSE and CLICK
     * bits.
     */
    public static int input(float u, float v, boolean hover, boolean press, int nav) {
        try {
            return handle(u, v, hover, press, nav);
        } catch (Throwable e) {
            Log.e(TAG, "the VR options' input failed", e);
            return CLOSE;
        }
    }

    private static int handle(float u, float v, boolean hover, boolean press, int nav) {
        if (config == null) {
            return CLOSE;
        }
        int out = 0;
        List<Row> rows = rows();
        // the pointer: what it is over (the row under it is the chosen one)
        int tab = -1, zone = -1;
        Hit over = null;
        if (hover) {
            float x = u * WIDTH, y = v * HEIGHT;
            for (Hit h : hits) {
                if (h.box.contains(x, y)) {
                    over = h;
                    if (h.kind == 0) {
                        tab = h.index;
                    } else if (h.kind == 2 || h.kind == 3 || h.kind == 6) {
                        zone = h.kind;
                    }
                    if (h.kind >= 1 && h.kind <= 3 && h.index != row) {
                        row = h.index;
                        out |= REDRAW | CLICK;
                    }
                    if (h.kind != 1) {
                        break;  // (the arrows lie on their row: they win)
                    }
                }
            }
        }
        if (tab != hoverTab || zone != hoverZone) {
            hoverTab = tab;
            hoverZone = zone;
            out |= REDRAW;
        }
        if (press && !wasPress && over != null) {
            out |= CLICK | REDRAW;
            switch (over.kind) {
                case 0:
                    setPage(over.index);
                    break;
                case 1:
                    out |= activate(rows, over.index, 1);
                    break;
                case 2:
                    out |= activate(rows, over.index, -1);
                    break;
                case 3:
                    out |= activate(rows, over.index, 1);
                    break;
                case 4:
                    scroll = Math.max(0, scroll - (onTextPage() ? 3 : 1));
                    break;
                case 5:
                    scroll += onTextPage() ? 3 : 1;
                    break;
                case 6:
                    return out | CLOSE;
                default:
                    break;
            }
        }
        wasPress = press;
        // the sticks and buttons
        if (nav != 0) {
            out |= REDRAW | CLICK;
            rows = rows();
            if ((nav & BACK) != 0) {
                return out | CLOSE;
            }
            if ((nav & PAGE_PREV) != 0) {
                setPage((page + tabCount() - 1) % tabCount());
            }
            if ((nav & PAGE_NEXT) != 0) {
                setPage((page + 1) % tabCount());
            }
            if (onTextPage() && (nav & (UP | DOWN | LEFT | RIGHT | ACTIVATE)) != 0) {
                // a read-only page: up and down scroll a line (up at its top goes to the tabs), left and right a page
                // (on the tabs: the next tab), A a page on
                int pageLines = Math.max(1, textVisible() - 2);
                if ((nav & UP) != 0) {
                    if (row >= 0 && scroll > 0) {
                        scroll--;
                    } else {
                        row = -1;
                    }
                }
                if ((nav & DOWN) != 0) {
                    if (row < 0) {
                        row = 0;
                    } else {
                        scroll++;
                    }
                }
                if ((nav & (LEFT | RIGHT)) != 0) {
                    int dir = (nav & LEFT) != 0 ? -1 : 1;
                    if (row < 0) {
                        setPage((page + tabCount() + dir) % tabCount());
                    } else {
                        scroll = Math.max(0, scroll + dir * pageLines);
                    }
                }
                if ((nav & ACTIVATE) != 0) {
                    if (row < 0) {
                        setPage((page + 1) % tabCount());
                    } else {
                        scroll += pageLines;
                    }
                }
                return out;
            }
            if ((nav & UP) != 0) {
                row = Math.max(-1, row - 1);
            }
            if ((nav & DOWN) != 0) {
                row = Math.min(rows.size() - 1, row + 1);
            }
            if ((nav & (LEFT | RIGHT)) != 0) {
                int dir = (nav & LEFT) != 0 ? -1 : 1;
                if (row < 0) {
                    setPage((page + tabCount() + dir) % tabCount());
                } else if (rows.get(row).option != null) {
                    out |= activate(rows, row, dir);
                }
            }
            if ((nav & ACTIVATE) != 0) {
                if (row < 0) {
                    setPage((page + 1) % tabCount());
                } else {
                    out |= activate(rows, row, 1);
                }
            }
        }
        // a note's time up
        boolean showing = System.currentTimeMillis() < messageUntil;
        if (showing != messageShown || messageChanged) {
            messageShown = showing;
            messageChanged = false;
            out |= REDRAW;
        }
        if (dirty) {
            out |= REDRAW;
        }
        return out;
    }

    private static void setPage(int p) {
        if (p != page) {
            page = p;
            row = 0;
            scroll = 0;
            dirty = true;
        }
    }

    /** The row's option changed a step (choices go round), or its button pressed. */
    private static int activate(List<Row> rows, int index, int dir) {
        if (index < 0 || index >= rows.size()) {
            return 0;
        }
        row = index;
        Row r = rows.get(index);
        try {
            if (r.button == 1) {
                config.recommended(Options.PAGES[page]);
                note("This page is back to the recommended settings.");
                changedSinceOpen = true;
                return SETTINGS_CHANGED;
            }
            if (r.button == 2) {
                saveLogs();
                return 0;
            }
            Options.Option o = r.option;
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
                at = (at + dir + o.values.length) % o.values.length;
                config.set(o, o.values[at]);
            }
            changedSinceOpen = true;
            Log.i(TAG, "vr options: " + o.key + " = " + config.get(o));
            return o.store == Options.Store.VR && !Options.nextStart(o) ? SETTINGS_CHANGED : 0;
        } catch (Throwable e) {
            note("Could not save that: " + e.getMessage());
            return 0;
        }
    }

    private static void note(String text) {
        message = text;
        messageUntil = System.currentTimeMillis() + 5000;
        messageChanged = true;
    }

    private static void saveLogs() {
        final Context c = context();
        note("Saving the logs\u2026");
        new Thread(new Runnable() {
            @Override
            public void run() {
                try {
                    String saved = LogExport.saveAll(c);
                    note(saved != null ? "Saved: " + saved : "The logs could not be saved to Downloads.");
                } catch (Throwable e) {
                    note("The logs could not be saved: " + e.getMessage());
                }
            }
        }, "vr-save-logs").start();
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
            out.rewind();
            bitmap.copyPixelsToBuffer(out);
            return true;
        } catch (Throwable e) {
            Log.e(TAG, "the VR options could not be drawn", e);
            return false;
        }
    }

    static final int NOTE_W = 1120, NOTE_H = 260;  // xr.h kCardWidth, kCardHeight
    private static Bitmap noteBitmap;
    private static Canvas noteCanvas;
    private static final Paint notePaint = new Paint(Paint.ANTI_ALIAS_FLAG);

    /**
     * A note (a hint, or the port's short notice) as a picture: its words wrapped on a dark card in the middle,
     * the rest clear. NOTE_W x NOTE_H RGBA, premultiplied, the top row first. False: not drawn (the headset's own letters
     * then).
     */
    public static boolean renderNote(String text, ByteBuffer out) {
        try {
            if (text == null || out == null || out.capacity() < NOTE_W * NOTE_H * 4) {
                return false;
            }
            if (noteBitmap == null) {
                noteBitmap = Bitmap.createBitmap(NOTE_W, NOTE_H, Bitmap.Config.ARGB_8888);
                noteCanvas = new Canvas(noteBitmap);
            }
            Canvas c = noteCanvas;
            Paint p = notePaint;
            c.drawColor(Color.TRANSPARENT, android.graphics.PorterDuff.Mode.CLEAR);
            p.setTypeface(Typeface.DEFAULT);
            float size = 42;  // 0.5.0: the card is 0.8 m wide now (was 1.3 m): the letters a little bigger in it
            List<String> lines = new ArrayList<>();
            // the largest size its words fit in four lines at
            for (; size >= 30; size -= 2) {
                p.setTextSize(size);
                lines = lines(p, text, NOTE_W - 120);
                if (lines.size() * (size * 1.3f) <= NOTE_H - 36 && lines.size() <= 5) {
                    break;
                }
            }
            float step = size * 1.3f;
            float widest = 0;
            for (String l : lines) {
                widest = Math.max(widest, p.measureText(l));
            }
            float boxW = Math.min(NOTE_W - 8, widest + 80), boxH = Math.min(NOTE_H - 8, lines.size() * step + 36);
            RectF box = new RectF((NOTE_W - boxW) / 2f, (NOTE_H - boxH) / 2f, (NOTE_W + boxW) / 2f, (NOTE_H + boxH) / 2f);
            p.setStyle(Paint.Style.FILL);
            p.setColor(Color.argb(225, 14, 17, 23));
            c.drawRoundRect(box, 22, 22, p);
            p.setColor(ACCENT);
            c.drawRoundRect(new RectF(box.left, box.top, box.left + 8, box.bottom), 4, 4, p);
            p.setColor(TEXT);
            float y = box.top + 18 + size;
            for (String l : lines) {
                c.drawText(l, (NOTE_W - p.measureText(l)) / 2f + 4, y, p);
                y += step;
            }
            out.rewind();
            noteBitmap.copyPixelsToBuffer(out);
            return true;
        } catch (Throwable e) {
            Log.e(TAG, "a note could not be drawn", e);
            return false;
        }
    }

    private static List<String> lines(Paint p, String text, float width) {
        List<String> out = new ArrayList<>();
        StringBuilder line = new StringBuilder();
        for (String word : text.split(" ")) {
            String next = line.length() == 0 ? word : line + " " + word;
            if (p.measureText(next) > width && line.length() > 0) {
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

    private static void draw() {
        Canvas c = canvas;
        hits.clear();
        c.drawColor(Color.TRANSPARENT, android.graphics.PorterDuff.Mode.CLEAR);
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(BG);
        c.drawRoundRect(new RectF(0, 0, WIDTH, HEIGHT), 28, 28, paint);

        // the title
        paint.setTypeface(Typeface.create(Typeface.DEFAULT, Typeface.BOLD));
        paint.setTextSize(34);
        paint.setColor(TEXT);
        c.drawText("VR options", PAD, 48, paint);
        paint.setTypeface(Typeface.DEFAULT);
        // the close box, top right
        RectF close = new RectF(WIDTH - PAD - 52, 12, WIDTH - PAD, 56);
        paint.setColor(hoverZone == 6 ? ACCENT : Color.rgb(52, 60, 76));
        c.drawRoundRect(close, 12, 12, paint);
        paint.setColor(Color.WHITE);
        paint.setStrokeWidth(4);
        c.drawLine(close.left + 16, close.top + 12, close.right - 16, close.bottom - 12, paint);
        c.drawLine(close.left + 16, close.bottom - 12, close.right - 16, close.top + 12, paint);
        hits.add(new Hit(close, 6, 0));
        paint.setTextSize(22);
        paint.setColor(DIM);
        String right = "Saved at once, as in the launcher \u00b7 B or a tap of Menu closes";
        c.drawText(right, close.left - 20 - paint.measureText(right), 46, paint);
        paint.setColor(ACCENT);
        c.drawRect(PAD, 62, WIDTH - PAD, 64, paint);

        // the pages
        String[] tabs = tabs();
        float tabSize = 24, inset = 36;
        float total = 0;
        for (int k = 0; k < 8; k++) {  // (the type and the insets shrink until every tab fits)
            paint.setTextSize(tabSize);
            total = 0;
            for (String p : tabs) {
                total += paint.measureText(p) + inset;
            }
            if (total + 6 * (tabs.length - 1) <= WIDTH - 2 * PAD) {
                break;
            }
            tabSize -= 1;
            inset = Math.max(20, inset - 2);
        }
        float x = PAD;
        float tabTop = TOP + 4, tabBottom = TOP + TABS_H - 6;
        float gap = Math.max(6, (WIDTH - 2 * PAD - total) / Math.max(1, tabs.length - 1));
        for (int i = 0; i < tabs.length; i++) {
            String p = tabs[i];
            float w = paint.measureText(p) + inset;
            RectF box = new RectF(x, tabTop, x + w, tabBottom);
            boolean on = i == page;
            boolean chosen = row < 0 && on;
            paint.setColor(on ? ACCENT : i == hoverTab ? Color.rgb(58, 66, 82) : PANEL);
            c.drawRoundRect(box, 14, 14, paint);
            if (chosen) {
                outline(c, box, 14, TEXT);
            }
            paint.setColor(on ? Color.WHITE : TEXT);
            paint.setTypeface(on ? Typeface.create(Typeface.DEFAULT, Typeface.BOLD) : Typeface.DEFAULT);
            c.drawText(p, x + inset / 2f, tabBottom - 15, paint);
            hits.add(new Hit(box, 0, i));
            x += w + gap;
        }
        paint.setTypeface(Typeface.DEFAULT);
        if (onTextPage()) {
            drawTextPage(c);
            return;
        }

        // the rows
        List<Row> rows = rows();
        int visible = Math.max(1, (LIST_BOTTOM - LIST_TOP) / ROW_H);
        if (row >= 0) {
            if (row < scroll) {
                scroll = row;
            } else if (row >= scroll + visible) {
                scroll = row - visible + 1;
            }
        }
        scroll = Math.max(0, Math.min(scroll, Math.max(0, rows.size() - visible)));
        for (int i = scroll; i < rows.size() && i < scroll + visible; i++) {
            float top = LIST_TOP + (i - scroll) * ROW_H;
            drawRow(c, rows.get(i), i, top);
        }
        if (scroll > 0) {
            arrowHint(c, "\u25b2 more", LIST_TOP - 2, 4);
        }
        if (scroll + visible < rows.size()) {
            arrowHint(c, "\u25bc more", LIST_BOTTOM + 2, 5);
        }

        // the chosen option's help
        float helpTop = LIST_BOTTOM + 14;
        paint.setColor(PANEL);
        c.drawRoundRect(new RectF(PAD, helpTop, WIDTH - PAD, HEIGHT - FOOT_H - 6), 16, 16, paint);
        Row chosen = row >= 0 && row < rows.size() ? rows.get(row) : null;
        String help;
        String after = "";
        if (chosen == null) {
            help = "Choose a page with the stick (left and right) or point at it. Down goes to its options.";
        } else if (chosen.button == 1) {
            help = "Every option on this page back to the one recommended for the Quest 3 (the launcher's defaults).";
        } else if (chosen.button == 2) {
            help = "Everything to send when something goes wrong (the VR log, the last crash report and records) in one "
                + "file: " + LogExport.where() + "/" + LogExport.ALL + ". The Files app, and a PC over USB, find it "
                + "there.";
        } else {
            Options.Option o = chosen.option;
            help = o.help.isEmpty() ? o.label + "." : o.help;
            if (Options.nextStart(o)) {
                after = "Takes effect the next time the game starts.";
            }
        }
        paint.setTextSize(23);
        paint.setColor(TEXT);
        float y = wrap(c, help, PAD + 18, helpTop + 34, WIDTH - 2 * PAD - 36, 30, after.isEmpty() ? 4 : 3);
        if (!after.isEmpty()) {
            paint.setColor(AMBER);
            c.drawText(after, PAD + 18, y, paint);
        }

        // the footer: a note, or how it works
        paint.setTextSize(21);
        boolean note = System.currentTimeMillis() < messageUntil && !message.isEmpty();
        paint.setColor(note ? AMBER : DIM);
        String foot = note ? message
            : "Stick: up and down to choose, left and right to change \u00b7 A: change \u00b7 Grips: pages \u00b7 "
                + "or point and pull the trigger";
        c.drawText(ellipsize(foot, WIDTH - 2 * PAD), PAD, HEIGHT - 16, paint);
    }

    /** A read-only page (All controls, Hints): its file's lines wrapped to the panel, scrolled. */
    private static void drawTextPage(Canvas c) {
        List<String[]> lines = textLines(page - Options.PAGES.length);
        int visible = textVisible();
        scroll = Math.max(0, Math.min(scroll, Math.max(0, lines.size() - visible)));
        float colX = PAD + 20, inputX = PAD + 20 + 380;
        for (int i = scroll; i < lines.size() && i < scroll + visible; i++) {
            String[] l = lines.get(i);
            float base = LIST_TOP + (i - scroll) * LINE_H + LINE_H - 9;
            if ("t".equals(l[0])) {
                paint.setTextSize(27);
                paint.setTypeface(Typeface.create(Typeface.DEFAULT, Typeface.BOLD));
                paint.setColor(Color.rgb(255, 106, 98));
                c.drawText(l[1], colX - 6, base, paint);
                paint.setTypeface(Typeface.DEFAULT);
            } else if ("r".equals(l[0])) {
                paint.setTextSize(23);
                paint.setTypeface(Typeface.create(Typeface.DEFAULT, Typeface.BOLD));
                paint.setColor(TEXT);
                c.drawText(l[1], colX, base, paint);
                paint.setTypeface(Typeface.DEFAULT);
                paint.setColor(DIM);
                c.drawText(l[2], inputX, base, paint);
            } else if ("p".equals(l[0])) {
                paint.setTextSize(23);
                paint.setColor(TEXT);
                c.drawText(l[1], colX, base, paint);
            }
        }
        if (scroll > 0) {
            arrowHint(c, "\u25b2 more", LIST_TOP - 2, 4);
        }
        if (scroll + visible < lines.size()) {
            arrowHint(c, "\u25bc more", TEXT_BOTTOM + 2, 5);
        }
        paint.setTextSize(21);
        boolean note = System.currentTimeMillis() < messageUntil && !message.isEmpty();
        paint.setColor(note ? AMBER : DIM);
        String foot = note ? message
            : "Stick: up and down to scroll, left and right a page \u00b7 Grips: pages \u00b7 B or Menu closes";
        c.drawText(ellipsize(foot, WIDTH - 2 * PAD), PAD, HEIGHT - 16, paint);
    }

    /**
     * The lines of read-only page `which` as drawn (each {"t", title} | {"r", action, input} | {"p", text} | {"s"} a
     * space), wrapped once for the panel: "## " starts a section, "Action | Input" is a row, any other line a paragraph.
     */
    private static List<String[]> textLines(int which) {
        String file = TEXT_FILES[Math.max(0, Math.min(which, TEXT_FILES.length - 1))];
        List<String[]> out = textLines.get(file);
        if (out != null) {
            return out;
        }
        out = new ArrayList<>();
        float colW = 360, inputW = WIDTH - 2 * PAD - 40 - 380, fullW = WIDTH - 2 * PAD - 40;
        for (String raw : readText(file).split("\n")) {
            String line = raw.trim();
            if (line.isEmpty()) {
                continue;
            }
            if (line.startsWith("## ")) {
                if (!out.isEmpty()) {
                    out.add(new String[] {"s"});
                }
                out.add(new String[] {"t", line.substring(3).trim()});
                continue;
            }
            int bar = line.indexOf('|');
            if (bar >= 0) {
                paint.setTextSize(23);
                paint.setTypeface(Typeface.create(Typeface.DEFAULT, Typeface.BOLD));
                List<String> a = wrapped(line.substring(0, bar).trim(), colW);
                paint.setTypeface(Typeface.DEFAULT);
                List<String> b = wrapped(line.substring(bar + 1).trim(), inputW);
                for (int i = 0; i < Math.max(a.size(), b.size()); i++) {
                    out.add(new String[] {"r", i < a.size() ? a.get(i) : "", i < b.size() ? b.get(i) : ""});
                }
                continue;
            }
            paint.setTextSize(23);
            paint.setTypeface(Typeface.DEFAULT);
            List<String> w = wrapped("\u2022 " + line, fullW);
            for (int i = 0; i < w.size(); i++) {
                out.add(new String[] {"p", i == 0 ? w.get(i) : "   " + w.get(i)});
            }
        }
        textLines.put(file, out);
        return out;
    }

    /** `text` broken into lines of at most `width` with the paint as it is set. */
    private static List<String> wrapped(String text, float width) {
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

    /** assets/vr/<name> as text (the launcher reads the same files). */
    private static String readText(String name) {
        StringBuilder out = new StringBuilder();
        Context c = context();
        if (c == null) {
            return "(not ready yet)";
        }
        try (java.io.BufferedReader reader = new java.io.BufferedReader(new java.io.InputStreamReader(
            c.getAssets().open("vr/" + name), java.nio.charset.StandardCharsets.UTF_8))) {
            for (String line = reader.readLine(); line != null; line = reader.readLine()) {
                out.append(line).append('\n');
            }
        } catch (Throwable e) {
            out.append(name).append(" is missing from this build.");
        }
        return out.toString();
    }

    private static void drawRow(Canvas c, Row r, int index, float top) {
        RectF box = new RectF(PAD, top + 3, WIDTH - PAD, top + ROW_H - 3);
        boolean chosen = index == row;
        paint.setColor(chosen ? Color.rgb(40, 50, 68) : (index % 2 == 0 ? PANEL : Color.argb(255, 20, 24, 32)));
        c.drawRoundRect(box, 12, 12, paint);
        if (chosen) {
            outline(c, box, 12, BLUE);
        }
        hits.add(new Hit(box, 1, index));
        paint.setTextSize(25);
        float base = top + ROW_H / 2f + 9;
        if (r.button != 0) {
            String text = r.button == 1 ? "Recommended settings for this page" : "Save the logs to Downloads";
            paint.setColor(chosen ? Color.WHITE : TEXT);
            paint.setTypeface(Typeface.create(Typeface.DEFAULT, Typeface.BOLD));
            c.drawText(text, (WIDTH - paint.measureText(text)) / 2f, base, paint);
            paint.setTypeface(Typeface.DEFAULT);
            return;
        }
        Options.Option o = r.option;
        paint.setColor(TEXT);
        float room = WIDTH - 2 * PAD - VALUE_W - 60;
        String label = ellipsize(o.label, Options.nextStart(o) ? room - 130 : room);
        c.drawText(label, PAD + 20, base, paint);
        if (Options.nextStart(o)) {
            float lx = PAD + 20 + paint.measureText(label) + 16;
            paint.setTextSize(19);
            paint.setColor(AMBER);
            c.drawText("next start", lx, base - 2, paint);
            paint.setTextSize(25);
        }
        // the value: less, the value, more
        float vr = WIDTH - PAD - 12, vl = vr - VALUE_W;
        RectF less = new RectF(vl, top + 8, vl + 52, top + ROW_H - 8);
        RectF more = new RectF(vr - 52, top + 8, vr, top + ROW_H - 8);
        hits.add(new Hit(less, 2, index));
        hits.add(new Hit(more, 3, index));
        for (int k = 0; k < 2; k++) {
            RectF b = k == 0 ? less : more;
            boolean hot = chosen && hoverZone == (k == 0 ? 2 : 3);
            paint.setColor(hot ? BLUE : Color.rgb(52, 60, 76));
            c.drawRoundRect(b, 10, 10, paint);
            paint.setColor(Color.WHITE);
            String a = k == 0 ? "\u25c0" : "\u25b6";
            paint.setTextSize(22);
            c.drawText(a, b.centerX() - paint.measureText(a) / 2f, b.centerY() + 8, paint);
        }
        paint.setTextSize(25);
        String value = shown(o);
        paint.setColor(chosen ? Color.WHITE : TEXT);
        paint.setTypeface(Typeface.create(Typeface.DEFAULT, Typeface.BOLD));
        value = ellipsize(value, VALUE_W - 124);
        c.drawText(value, (less.right + more.left) / 2f - paint.measureText(value) / 2f, base, paint);
        paint.setTypeface(Typeface.DEFAULT);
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

    private static void arrowHint(Canvas c, String text, float y, int kind) {
        paint.setTextSize(18);
        paint.setColor(DIM);
        float w = paint.measureText(text);
        c.drawText(text, (WIDTH - w) / 2f, kind == 4 ? y : y + 14, paint);
        hits.add(new Hit(new RectF((WIDTH - w) / 2f - 40, y - 20, (WIDTH + w) / 2f + 40, y + 20), kind, 0));
    }

    private static void outline(Canvas c, RectF box, float r, int color) {
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(3);
        paint.setColor(color);
        c.drawRoundRect(box, r, r, paint);
        paint.setStyle(Paint.Style.FILL);
    }

    private static String ellipsize(String s, float width) {
        if (paint.measureText(s) <= width) {
            return s;
        }
        int n = paint.breakText(s, true, width - paint.measureText("\u2026"), null);
        return s.substring(0, Math.max(0, n)) + "\u2026";
    }

    /** Words wrapped into lines of `width`, at most `lines` of them; the baseline after the last. */
    private static float wrap(Canvas c, String text, float x, float y, float width, float step, int lines) {
        String[] words = text.split(" ");
        StringBuilder line = new StringBuilder();
        int drawn = 0;
        for (int i = 0; i < words.length; i++) {
            String next = line.length() == 0 ? words[i] : line + " " + words[i];
            if (paint.measureText(next) > width && line.length() > 0) {
                if (drawn == lines - 1) {
                    c.drawText(ellipsize(next, width), x, y, paint);
                    return y + step;
                }
                c.drawText(line.toString(), x, y, paint);
                y += step;
                drawn++;
                line.setLength(0);
                line.append(words[i]);
            } else {
                line.setLength(0);
                line.append(next);
            }
        }
        if (line.length() > 0) {
            c.drawText(line.toString(), x, y, paint);
            y += step;
        }
        return y;
    }
}
