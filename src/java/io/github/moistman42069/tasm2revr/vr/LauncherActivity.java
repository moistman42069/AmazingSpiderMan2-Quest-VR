// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.moistman42069.tasm2revr.vr;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.Dialog;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.res.AssetFileDescriptor;
import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.LayerDrawable;
import android.graphics.drawable.StateListDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.method.LinkMovementMethod;
import android.text.util.Linkify;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.BufferedReader;
import java.io.File;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * The launcher (as the owner's other Quest ports have one): a 2D panel with a header, a navigation rail and pages of
 * cards. Play (the crash banner, quick choices, updates), Options (best for the Quest 3 unless changed), Controls,
 * What's new, Logs (the crash report first, then the VR log), About (credits, links, notices).
 */
public final class LauncherActivity extends Activity {
    static final int BG_TOP = 0xff0d1328, BG_BOTTOM = 0xff070a15, RAIL = 0xff0a0f1f, PANEL = 0xff131a2f,
        PANEL_HI = 0xff1b2442, EDGE = 0xff28324f, EDGE_HI = 0xff3d4a72, RED = 0xffd8242d, RED_DEEP = 0xff8a0e18,
        RED_LIGHT = 0xffff6a62, BLUE_DEEP = 0xff0b1c4a, INK = 0xfff3f5fb, MUTED = 0xffa6b0c9, FAINT = 0xff6f7a99,
        GOOD = 0xff82d9a4, WARN = 0xffffbe5c, BUTTON = 0xff1c2543, BUTTON_HI = 0xff26315a, BUTTON_DOWN = 0xff121933;

    private static final String[] TABS = {"Play", "Options", "Controls", "Hints", "What's new", "Logs", "About"};
    private static final int PLAY = 0, OPTIONS = 1, CONTROLS = 2, HINTS = 3, NEWS = 4, LOGS = 5, ABOUT = 6;

    static final String REDMEMORIES_URL = "https://github.com/RedMemories/TheAmazingSpiderman2Revived";
    static final String PROFILE_URL = "https://github.com/moistman42069";
    /** The owner's public VR projects: {repository, title, one line}. */
    private static final String[][] PORTS = {
        {"SpiderMan2-Quest-VR", "Spider-Man 2 Quest VR", "The 2004 GameCube game in VR: hand-driven web swinging and "
            + "Arkham-style combat."},
        {"SilentHill3-Quest-VR", "Silent Hill 3 Quest VR", "Standalone on Quest, on the sh3-nx recompilation."},
        {"JakAndDaxter-Quest-VR", "Jak and Daxter Quest VR", "The Jak trilogy in VR, on Quest and PC VR."},
        {"RatchetAndClank-Quest-VR", "Ratchet & Clank Quest VR", "Ratchet & Clank in VR, on Quest and PC VR."},
        {"HaloCE-DecompRemix-VR-PC-Android", "Halo CE Decomp Remix VR", "Halo CE on Quest, Pico, PC VR, PC and "
            + "Android."},
        {"OpenCE-VR", "OpenCE VR", "Halo CE on standalone Quest and Android."},
        {"MCCVR-Halo-Build", "Halo MCC VR", "An experimental VR mod for Halo: MCC on PC."},
        {"Project06-VR", "Project 06 VR", "The Android Project 06 port in VR on Quest 3."},
    };

    private final Handler handler = new Handler(Looper.getMainLooper());
    private final AtomicBoolean crashCheck = new AtomicBoolean();
    private final List<LinearLayout> navItems = new ArrayList<>();
    private ScrollView scroll;
    private LinearLayout page;
    private int tab = PLAY;
    private String optionsPage = Options.VIEW;
    private Config config;
    private String note = "";
    private String version;
    private boolean starting;
    /** 0.6.4: which run's log the Logs page shows: 0 the last, 1..3 the runs before (vr_log_prev*.txt). */
    private int logRun;
    private static final String[] LOG_FILES = {"vr_log.txt", "vr_log_prev.txt", "vr_log_prev2.txt", "vr_log_prev3.txt"};
    private Boolean filesReady;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        config = new Config(this);
        version = Updater.version(this);
        GameHooks.folder(this);  // Android/data/<package>/files: the game's VR log and reports go there
        buildFrame();
        showTab(PLAY);
        showWhatsNewOnce();
        Updater.maybeCheck(this, this::updatesChanged);
    }

    @Override
    protected void onResume() {
        super.onResume();
        config.reload();
        filesReady = null;
        showTab(tab);
        lookForCrash();
    }

    // ---- The crash report: looked for on a background thread each time the launcher comes up

    private void lookForCrash() {
        if (!crashCheck.compareAndSet(false, true)) {
            return;
        }
        final android.content.Context app = getApplicationContext();
        Thread t = new Thread(() -> {
            boolean found = CrashReport.collect(app);
            try {
                LogExport.auto(app);  // the logs in Download/TASM2 Quest VR when they changed (option)
            } catch (Throwable ignored) {
                // the Logs page's buttons still save them
            }
            crashCheck.set(false);
            if (found) {
                handler.post(() -> {
                    if (!isFinishing() && !starting) {
                        refreshNav();
                        showTab(tab);
                    }
                });
            }
        }, "vr-crash-check");
        t.setDaemon(true);
        t.start();
    }

    // ---- Building blocks

    private int dp(float value) {
        return Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, value, getResources().getDisplayMetrics()));
    }

    private TextView text(String words, float size, int colour, boolean bold) {
        TextView view = new TextView(this);
        view.setText(words);
        view.setTextSize(size);
        view.setTextColor(colour);
        view.setLineSpacing(dp(2), 1f);
        view.setTypeface(bold ? Typeface.create("sans-serif-condensed", Typeface.BOLD) : Typeface.create("sans-serif",
            Typeface.NORMAL));
        return view;
    }

    private TextView title(String words) {
        TextView view = text(words, 19, INK, true);
        view.setPadding(0, 0, 0, dp(4));
        return view;
    }

    private TextView body(String words) {
        TextView view = text(words, 14, MUTED, false);
        view.setPadding(0, dp(2), 0, dp(2));
        return view;
    }

    private GradientDrawable plate(int fill, int edge, float radius) {
        GradientDrawable plate = new GradientDrawable();
        plate.setColor(fill);
        if (edge != 0) {
            plate.setStroke(dp(1), edge);
        }
        plate.setCornerRadius(dp(radius));
        return plate;
    }

    private GradientDrawable gradient(int from, int to, float radius) {
        GradientDrawable g = new GradientDrawable(GradientDrawable.Orientation.LEFT_RIGHT, new int[] {from, to});
        g.setCornerRadius(dp(radius));
        return g;
    }

    /** Pressed, hovered (the Quest's pointer), focused, normal. */
    private static StateListDrawable states(Drawable normal, Drawable hover, Drawable down) {
        StateListDrawable s = new StateListDrawable();
        s.addState(new int[] {android.R.attr.state_pressed}, down);
        s.addState(new int[] {android.R.attr.state_hovered}, hover);
        s.addState(new int[] {android.R.attr.state_focused}, hover);
        s.addState(new int[0], normal);
        return s;
    }

    private Button button(String label, View.OnClickListener action) {
        Button b = new Button(this);
        b.setText(label);
        b.setAllCaps(false);
        b.setTextSize(15);
        b.setTextColor(INK);
        b.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        b.setStateListAnimator(null);
        b.setMinHeight(dp(44));
        b.setMinimumHeight(dp(44));
        b.setMinWidth(0);
        b.setMinimumWidth(0);
        b.setPadding(dp(14), dp(8), dp(14), dp(8));
        b.setBackground(states(plate(BUTTON, EDGE, 10), plate(BUTTON_HI, EDGE_HI, 10), plate(BUTTON_DOWN, EDGE_HI, 10)));
        b.setOnClickListener(action);
        return b;
    }

    private Button primary(String label, View.OnClickListener action) {
        Button b = button(label, action);
        b.setTextSize(24);
        b.setTypeface(Typeface.create("sans-serif-condensed", Typeface.BOLD));
        b.setLetterSpacing(0.04f);
        b.setBackground(states(gradient(RED, RED_DEEP, 14), gradient(RED_LIGHT, RED, 14), gradient(RED_DEEP, RED_DEEP,
            14)));
        return b;
    }

    private Button segment(String label, boolean selected, View.OnClickListener action) {
        Button b = button(label, action);
        b.setTextSize(14);
        if (selected) {
            b.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
            b.setBackground(states(gradient(RED, RED_DEEP, 10), gradient(RED_LIGHT, RED, 10), plate(RED_DEEP, 0, 10)));
        }
        return b;
    }

    private LinearLayout card() {
        return card(PANEL, EDGE);
    }

    private LinearLayout card(int fill, int edge) {
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setBackground(plate(fill, edge, 14));
        card.setPadding(dp(22), dp(18), dp(22), dp(18));
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
            ViewGroup.LayoutParams.WRAP_CONTENT);
        params.bottomMargin = dp(14);
        card.setLayoutParams(params);
        return card;
    }

    private LinearLayout row() {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        return row;
    }

    private void addWeighted(LinearLayout row, View view, float weight) {
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, weight);
        params.rightMargin = dp(6);
        row.addView(view, params);
    }

    private View gap(int height) {
        View v = new View(this);
        v.setLayoutParams(new LinearLayout.LayoutParams(1, dp(height)));
        return v;
    }

    private TextView mono(String words) {
        TextView view = text(words, 12, INK, false);
        view.setTypeface(Typeface.MONOSPACE);
        view.setPadding(dp(12), dp(10), dp(12), dp(10));
        view.setBackground(plate(0xff0a0e1b, EDGE, 8));
        return view;
    }

    // ---- The frame: header, rail, page

    /** A web strung from the header's top-right corner, faint (the panel's only decoration; original art). */
    private static final class WebPattern extends Drawable {
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path path = new Path();

        WebPattern(float strokePx) {
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(strokePx);
            paint.setColor(0x2effffff);
        }

        @Override
        public void draw(Canvas canvas) {
            Rect b = getBounds();
            float cx = b.right - b.height() * 0.35f, cy = b.top - b.height() * 0.25f;
            float reach = b.height() * 2.6f;
            int spokes = 11;
            double from = Math.toRadians(95), to = Math.toRadians(235);
            float[] ax = new float[spokes], ay = new float[spokes];
            canvas.save();
            canvas.clipRect(b);
            for (int i = 0; i < spokes; i++) {
                double a = from + (to - from) * i / (spokes - 1);
                ax[i] = (float) Math.cos(a);
                ay[i] = (float) Math.sin(a);
                canvas.drawLine(cx, cy, cx + ax[i] * reach, cy + ay[i] * reach, paint);
            }
            for (int ring = 1; ring <= 9; ring++) {
                float r = reach * ring / 9.5f;
                path.reset();
                for (int i = 0; i < spokes; i++) {
                    float x = cx + ax[i] * r, y = cy + ay[i] * r;
                    if (i == 0) {
                        path.moveTo(x, y);
                    } else {
                        // each thread sags toward the centre between two spokes
                        float mx = cx + (ax[i] + ax[i - 1]) * 0.5f * r * 0.9f;
                        float my = cy + (ay[i] + ay[i - 1]) * 0.5f * r * 0.9f;
                        path.quadTo(mx, my, x, y);
                    }
                }
                canvas.drawPath(path, paint);
            }
            canvas.restore();
        }

        @Override
        public void setAlpha(int alpha) {
            paint.setAlpha(alpha);
        }

        @Override
        public void setColorFilter(ColorFilter filter) {
            paint.setColorFilter(filter);
        }

        @Override
        public int getOpacity() {
            return PixelFormat.TRANSLUCENT;
        }
    }

    private View header() {
        FrameLayout head = new FrameLayout(this);
        GradientDrawable sky = new GradientDrawable(GradientDrawable.Orientation.TL_BR,
            new int[] {0xffc0141e, 0xff6b0f33, BLUE_DEEP});
        head.setBackground(new LayerDrawable(new Drawable[] {sky, new WebPattern(dp(1.1f))}));
        LinearLayout titles = new LinearLayout(this);
        titles.setOrientation(LinearLayout.VERTICAL);
        titles.setPadding(dp(28), dp(18), dp(28), dp(18));
        TextView name = text("TASM2 QUEST VR", 32, INK, true);
        name.setLetterSpacing(0.07f);
        titles.addView(name);
        titles.addView(text("The Amazing Spider-Man 2 Revived, in VR", 17, 0xebffffff, false));
        TextView based = text("Based on The Amazing Spider-Man 2 Revived by RedMemories", 12, 0xb8ffffff, false);
        based.setPadding(0, dp(6), 0, 0);
        titles.addView(based);
        head.addView(titles);
        TextView chip = text("v" + version, 14, INK, true);
        chip.setBackground(plate(0x33ffffff, 0x66ffffff, 20));
        chip.setPadding(dp(14), dp(5), dp(14), dp(5));
        FrameLayout.LayoutParams chipAt = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
            ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.END | Gravity.TOP);
        chipAt.setMargins(0, dp(20), dp(24), 0);
        head.addView(chip, chipAt);
        return head;
    }

    private void buildFrame() {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackground(new GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM, new int[] {BG_TOP, BG_BOTTOM}));
        root.addView(header());
        View stripe = new View(this);
        stripe.setBackground(new GradientDrawable(GradientDrawable.Orientation.LEFT_RIGHT, new int[] {RED, 0xff2a56c8}));
        root.addView(stripe, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(3)));

        LinearLayout body = new LinearLayout(this);
        body.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout rail = new LinearLayout(this);
        rail.setOrientation(LinearLayout.VERTICAL);
        rail.setBackgroundColor(RAIL);
        rail.setPadding(0, dp(14), 0, dp(12));
        for (int i = 0; i < TABS.length; i++) {
            final int index = i;
            LinearLayout item = new LinearLayout(this);
            item.setOrientation(LinearLayout.HORIZONTAL);
            item.setGravity(Gravity.CENTER_VERTICAL);
            item.setClickable(true);
            item.setFocusable(true);
            item.setOnClickListener(view -> showTab(index));
            View bar = new View(this);
            LinearLayout.LayoutParams barAt = new LinearLayout.LayoutParams(dp(4), dp(28));
            barAt.rightMargin = dp(18);
            item.addView(bar, barAt);
            TextView label = text(TABS[i], 17, MUTED, false);
            label.setCompoundDrawablePadding(dp(10));
            item.addView(label);
            LinearLayout.LayoutParams itemAt = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(54));
            itemAt.setMargins(dp(8), dp(2), dp(8), dp(2));
            rail.addView(item, itemAt);
            navItems.add(item);
        }
        View push = new View(this);
        rail.addView(push, new LinearLayout.LayoutParams(1, 0, 1));
        TextView fine = text("Unofficial fan port.\nNot affiliated with Gameloft, Marvel or Sony.", 11, FAINT, false);
        fine.setPadding(dp(20), 0, dp(14), 0);
        rail.addView(fine);
        body.addView(rail, new LinearLayout.LayoutParams(dp(214), ViewGroup.LayoutParams.MATCH_PARENT));
        View line = new View(this);
        line.setBackgroundColor(EDGE);
        body.addView(line, new LinearLayout.LayoutParams(dp(1), ViewGroup.LayoutParams.MATCH_PARENT));

        scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setPadding(dp(24), dp(20), dp(24), dp(10));
        scroll.addView(page);
        body.addView(scroll, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1));
        root.addView(body, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));
        setContentView(root);
    }

    private void refreshNav() {
        boolean crash = CrashReport.pending(this) != null;
        for (int i = 0; i < navItems.size(); i++) {
            LinearLayout item = navItems.get(i);
            boolean on = i == tab;
            item.setBackground(states(plate(on ? PANEL_HI : 0, 0, 10), plate(on ? PANEL_HI : 0xff151d37, 0, 10),
                plate(PANEL_HI, 0, 10)));
            item.getChildAt(0).setBackground(plate(on ? RED : 0, 0, 2));
            TextView label = (TextView) item.getChildAt(1);
            label.setTextColor(on ? INK : MUTED);
            label.setTypeface(on ? Typeface.create("sans-serif-medium", Typeface.BOLD) : Typeface.create("sans-serif",
                Typeface.NORMAL));
            Drawable dot = null;
            if (i == LOGS && crash) {
                GradientDrawable d = new GradientDrawable();
                d.setShape(GradientDrawable.OVAL);
                d.setColor(RED_LIGHT);
                d.setBounds(0, 0, dp(9), dp(9));
                dot = d;
            }
            label.setCompoundDrawables(null, null, dot, null);
        }
    }

    private void showTab(int index) {
        if (index != tab) {
            scroll.scrollTo(0, 0);
        }
        tab = index;
        if (index == LOGS) {
            CrashReport.dismiss(this);  // looked at: the banner and the rail's dot go
        }
        refreshNav();
        page.removeAllViews();
        switch (index) {
            case PLAY: showPlay(); break;
            case OPTIONS: showOptions(); break;
            case CONTROLS: showControls(); break;
            case HINTS: showHints(); break;
            case NEWS: showNews(); break;
            case LOGS: showLogs(); break;
            default: showAbout(); break;
        }
    }

    // ---- Play

    private int gamePid() {
        ActivityManager am = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
        List<ActivityManager.RunningAppProcessInfo> list = am == null ? null : am.getRunningAppProcesses();
        if (list != null) {
            String name = getPackageName() + ":game";
            for (ActivityManager.RunningAppProcessInfo info : list) {
                if (name.equals(info.processName)) {
                    return info.pid;
                }
            }
        }
        return 0;
    }

    /** As RedMemories' SetupActivity decides it: each data file in the OBB folder (or files/obb) at the bundled size. */
    private boolean gameFilesReady() {
        if (filesReady != null) {
            return filesReady;
        }
        String pkg = getPackageName();
        String[][] obbs = {{"obb/main.obb", "main.12032." + pkg + ".obb"}, {"obb/patch.obb", "patch.12723." + pkg
            + ".obb"}, {"obb/hd_textures.pak", "hd_textures.pak"}};
        boolean ready = true;
        for (String[] obb : obbs) {
            long size;
            try (AssetFileDescriptor fd = getAssets().openFd(obb[0])) {
                size = fd.getLength();
            } catch (IOException e) {
                continue;
            }
            File inObb = getObbDir() == null ? null : new File(getObbDir(), obb[1]);
            File inFiles = new File(new File(getFilesDir(), "obb"), obb[1]);
            boolean here = (inObb != null && inObb.isFile() && inObb.length() == size)
                || (inFiles.isFile() && inFiles.length() == size);
            ready &= here;
        }
        filesReady = ready;
        return ready;
    }

    private void showPlay() {
        String crash = CrashReport.pending(this);
        if (crash != null) {
            LinearLayout banner = card(0xff2b0d15, RED);
            banner.addView(text("The game stopped last time", 18, RED_LIGHT, true));
            banner.addView(text(crash, 14, INK, false));
            LinearLayout actions = row();
            actions.setPadding(0, dp(10), 0, 0);
            addWeighted(actions, button("See the report", v -> showTab(LOGS)), 1);
            addWeighted(actions, button("Dismiss", v -> {
                CrashReport.dismiss(this);
                showTab(PLAY);
            }), 1);
            banner.addView(actions);
            page.addView(banner);
        }

        LinearLayout hero = card(PANEL, EDGE_HI);
        hero.addView(text("Ready to swing", 24, INK, true));
        if (gameFilesReady()) {
            hero.addView(text("Game files: ready.", 14, GOOD, false));
        } else {
            hero.addView(body("First start: the game unpacks its files before it opens (about a minute; about 1.6 GB "
                + "of free space needed). After an update only what changed is copied again."));
        }
        if (gamePid() > 0) {
            hero.addView(text("The game is still open in the background: Play starts it fresh.", 13, WARN, false));
        }
        if (!note.isEmpty()) {
            hero.addView(text(note, 14, RED_LIGHT, false));
            note = "";
        }
        Button play = primary(starting ? "Starting..." : "Play in VR", v -> play());
        play.setEnabled(!starting);
        LinearLayout.LayoutParams playAt = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(86));
        playAt.topMargin = dp(14);
        playAt.bottomMargin = dp(8);
        hero.addView(play, playAt);
        hero.addView(text("Put the headset on: the game opens around you. Before play its menus are on a big screen: "
            + "point with either controller and pull the trigger.", 13, FAINT, false));
        page.addView(hero);

        LinearLayout quick = card();
        quick.addView(title("Quick choices"));
        quick.addView(optionRow(Options.CAMERA, false));
        quick.addView(gap(10));
        quick.addView(optionRow(Options.TURN, false));
        TextView more = text("Everything else is in Options. Changes apply the next time the game starts.", 12, FAINT,
            false);
        more.setPadding(0, dp(10), 0, 0);
        quick.addView(more);
        page.addView(quick);

        LinearLayout tiles = row();
        tiles.setGravity(Gravity.TOP);
        String[][] how = {
            {"Swing", "Hand open, pull a trigger: a web flies where you point. Pull that hand toward you to swing, let go to fly."},
            {"Fight", "Grip to make a fist and punch. Pull a trigger with an open hand to web them. Lean or duck to dodge."},
            {"Phone", "Reach behind your hip and hold the grip: the phone comes out. Tap it with your other hand."},
        };
        for (String[] t : how) {
            LinearLayout tile = card();
            tile.setPadding(dp(18), dp(14), dp(18), dp(14));
            tile.addView(text(t[0], 17, RED_LIGHT, true));
            tile.addView(text(t[1], 13, MUTED, false));
            LinearLayout.LayoutParams at = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1);
            at.rightMargin = t == how[how.length - 1] ? 0 : dp(12);
            at.bottomMargin = dp(14);
            tiles.addView(tile, at);
        }
        page.addView(tiles);
        showUpdates();
    }

    private void play() {
        if (starting) {
            return;
        }
        try {
            config.writeForGame();
        } catch (IOException e) {
            note = "The options could not be saved: " + e.getMessage();
            showTab(PLAY);
            return;
        }
        CrashReport.dismiss(this);
        starting = true;
        showTab(PLAY);
        int pid = gamePid();
        if (pid > 0) {
            // A game left open (in the background, or stuck) is ended first: the game runs once per process.
            android.os.Process.killProcess(pid);
            waitForGameToEnd(System.currentTimeMillis() + 3000);
        } else {
            startGame();
        }
    }

    private void waitForGameToEnd(long deadline) {
        if (gamePid() > 0 && System.currentTimeMillis() < deadline) {
            handler.postDelayed(() -> waitForGameToEnd(deadline), 100);
            return;
        }
        CrashReport.markSeen(this, System.currentTimeMillis());  // that kill is not a crash
        startGame();
    }

    private void startGame() {
        Intent game = new Intent().setClassName(this, "com.redmemories.asm2.SetupActivity");
        try {
            startActivity(game);
        } catch (RuntimeException e) {
            starting = false;
            note = "The game could not be started: " + e.getMessage();
            showTab(PLAY);
            return;
        }
        // As the owner's other ports: the panel goes as the headset turns to the game (the game has its own task).
        finish();
    }

    // ---- Updates

    private TextView updateText;

    private final Runnable updateWatcher = new Runnable() {
        @Override
        public void run() {
            if (updateText != null) {
                updateText.setText(updateLine());
            }
            if (Updater.STATE.busy) {
                handler.postDelayed(this, 300);
            }
        }
    };

    private String updateLine() {
        return Updater.STATE.percent >= 0 ? "Downloading: " + Updater.STATE.percent + "%" : Updater.status(this);
    }

    private void showUpdates() {
        LinearLayout card = card();
        card.addView(title("Updates"));
        updateText = text(updateLine(), 14, INK, false);
        card.addView(updateText);
        card.addView(text("Installed: " + version + ". The launcher asks GitHub for this project's releases; nothing of "
            + "yours is sent.", 12, FAINT, false));
        LinearLayout actions = row();
        actions.setPadding(0, dp(10), 0, 0);
        String tag = Updater.STATE.tag;
        if (tag != null) {
            String label = (Updater.STATE.ready ? "Install " : "Download and install ") + tag.substring(1);
            Button get = segment(label, true, v -> {
                Updater.download(this, this::updatesChanged);
                handler.post(updateWatcher);
            });
            addWeighted(actions, get, 2);
        }
        addWeighted(actions, button("Check now", v -> {
            Updater.check(this, this::updatesChanged);
            handler.post(updateWatcher);
        }), 1);
        addWeighted(actions, button("Automatic checks: " + (Updater.automatic(this) ? "On" : "Off"), v -> {
            Updater.setAutomatic(this, !Updater.automatic(this));
            showTab(PLAY);
        }), 1);
        card.addView(actions);
        page.addView(card);
    }

    private void updatesChanged() {
        if (tab == PLAY && !isFinishing() && !starting) {
            showTab(PLAY);
        }
    }

    // ---- Options

    private void showOptions() {
        LinearLayout pages = row();
        pages.setPadding(0, 0, 0, dp(12));
        for (String name : Options.PAGES) {
            Button chip = segment(name, name.equals(optionsPage), v -> {
                optionsPage = name;
                scroll.scrollTo(0, 0);
                showTab(OPTIONS);
            });
            chip.setTextSize(13);
            chip.setPadding(dp(6), dp(8), dp(6), dp(8));
            chip.setMaxLines(1);
            // each as wide as its name needs (the same width for all put "Hands and haptics" on two lines)
            addWeighted(pages, chip, chip.getPaint().measureText(name) / getResources().getDisplayMetrics().density + 28);
        }
        page.addView(pages);

        LinearLayout top = card();
        LinearLayout head = row();
        LinearLayout words = new LinearLayout(this);
        words.setOrientation(LinearLayout.VERTICAL);
        words.addView(title(optionsPage));
        words.addView(text("The defaults are the best for the Quest 3 and are already in use. Changes apply the next "
            + "time the game starts. In the game, hold the Menu button (left controller) for these same options in the "
            + "headset: most apply at once there.", 13, MUTED, false));
        head.addView(words, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        head.addView(button("Back to the defaults", v -> {
            try {
                config.recommended(optionsPage);
            } catch (IOException e) {
                note = "Could not save: " + e.getMessage();
            }
            showTab(OPTIONS);
        }));
        top.addView(head);
        if (!note.isEmpty()) {
            top.addView(text(note, 14, RED_LIGHT, false));
            note = "";
        }
        page.addView(top);

        for (Options.Option option : Options.ALL) {
            if (option.page.equals(optionsPage)) {
                LinearLayout c = card();
                c.addView(optionRow(option, true));
                page.addView(c);
            }
        }
    }

    private boolean isDefault(Options.Option option, String current) {
        try {
            return option.kind == Options.Kind.NUMBER
                ? Math.abs(Float.parseFloat(current) - Float.parseFloat(option.fallback)) < 1e-4f
                : current.equals(option.fallback);
        } catch (NumberFormatException e) {
            return false;
        }
    }

    /** One option: its name and help on the left, its choices (or - value +) on the right. */
    private LinearLayout optionRow(Options.Option option, boolean help) {
        final int back = tab;
        String current = config.get(option);
        LinearLayout r = row();
        LinearLayout left = new LinearLayout(this);
        left.setOrientation(LinearLayout.VERTICAL);
        LinearLayout name = row();
        name.addView(text(option.label, 16, INK, true));
        if (!isDefault(option, current)) {
            TextView changed = text("changed", 11, WARN, false);
            changed.setBackground(plate(0x22ffbe5c, 0x66ffbe5c, 8));
            changed.setPadding(dp(7), dp(1), dp(7), dp(1));
            LinearLayout.LayoutParams at = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
            at.leftMargin = dp(10);
            name.addView(changed, at);
        }
        left.addView(name);
        if (help && !option.help.isEmpty()) {
            TextView h = text(option.help, 13, MUTED, false);
            h.setPadding(0, dp(3), dp(14), 0);
            left.addView(h);
        }
        r.addView(left, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));

        LinearLayout control = row();
        int width;
        if (option.kind == Options.Kind.NUMBER) {
            width = 300;
            addWeighted(control, button("−", v -> {
                try {
                    config.step(option, -1);
                } catch (IOException e) {
                    note = "Could not save: " + e.getMessage();
                }
                showTab(back);
            }), 1);
            TextView value = text(current + (option.unit.isEmpty() ? "" : " " + option.unit), 17, INK, true);
            value.setGravity(Gravity.CENTER);
            addWeighted(control, value, 2);
            addWeighted(control, button("+", v -> {
                try {
                    config.step(option, 1);
                } catch (IOException e) {
                    note = "Could not save: " + e.getMessage();
                }
                showTab(back);
            }), 1);
        } else {
            int longest = 0;
            for (String n : option.names) {
                longest = Math.max(longest, n.length());
            }
            width = Math.min(520, option.names.length * Math.max(110, 9 * longest + 34));
            for (int i = 0; i < option.names.length; i++) {
                final String value = option.values[i];
                addWeighted(control, segment(option.names[i], value.equals(current), v -> {
                    try {
                        config.set(option, value);
                    } catch (IOException e) {
                        note = "Could not save: " + e.getMessage();
                    }
                    showTab(back);
                }), 1);
            }
        }
        r.addView(control, new LinearLayout.LayoutParams(dp(width), ViewGroup.LayoutParams.WRAP_CONTENT));
        return r;
    }

    // ---- Controls (assets/vr/controls.txt: "## Section", "Action | Input")

    private void showControls() {
        LinearLayout intro = card();
        intro.addView(title("Controls"));
        intro.addView(body("Meta Quest Touch controllers. There is no D-pad: what the phone game did with touches is "
            + "your hands, your body and the buttons. Left-handed (Options, Controls) swaps the sides."));
        page.addView(intro);
        LinearLayout section = null;
        int stripe = 0;
        for (String raw : readAsset("controls.txt").split("\n")) {
            String line = raw.trim();
            if (line.isEmpty()) {
                continue;
            }
            if (line.startsWith("## ")) {
                section = card();
                section.addView(text(line.substring(3), 18, RED_LIGHT, true));
                page.addView(section);
                stripe = 0;
                continue;
            }
            if (section == null) {
                section = card();
                page.addView(section);
            }
            int bar = line.indexOf('|');
            if (bar < 0) {
                section.addView(body(line));
                continue;
            }
            LinearLayout r = row();
            r.setGravity(Gravity.TOP);
            r.setPadding(dp(12), dp(8), dp(12), dp(8));
            if (stripe++ % 2 == 0) {
                r.setBackground(plate(0x0dffffff, 0, 8));
            }
            TextView action = text(line.substring(0, bar).trim(), 15, INK, true);
            TextView input = text(line.substring(bar + 1).trim(), 14, MUTED, false);
            r.addView(action, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.38f));
            r.addView(input, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.62f));
            section.addView(r);
        }
    }

    // ---- Hints (assets/vr/hints.txt: "## Section", then one hint a line; 0.6.4: every hint the headset shows, and
    // the same page in the headset's VR menu)

    private void showHints() {
        LinearLayout intro = card();
        intro.addView(title("Hints"));
        intro.addView(body("Every hint the game shows in the headset, in one place (they come up once each, never in a "
            + "fight). The VR menu in the headset (hold Menu) has this page and the controls too."));
        page.addView(intro);
        LinearLayout section = null;
        for (String raw : readAsset("hints.txt").split("\n")) {
            String line = raw.trim();
            if (line.isEmpty()) {
                continue;
            }
            if (line.startsWith("## ")) {
                section = card();
                section.addView(text(line.substring(3), 18, RED_LIGHT, true));
                page.addView(section);
                continue;
            }
            if (section == null) {
                section = card();
                page.addView(section);
            }
            LinearLayout r = row();
            r.setGravity(Gravity.TOP);
            r.setPadding(dp(4), dp(6), dp(8), dp(4));
            View dot = new View(this);
            GradientDrawable d = new GradientDrawable();
            d.setShape(GradientDrawable.OVAL);
            d.setColor(RED_LIGHT);
            dot.setBackground(d);
            LinearLayout.LayoutParams dotAt = new LinearLayout.LayoutParams(dp(7), dp(7));
            dotAt.setMargins(dp(2), dp(8), dp(12), 0);
            r.addView(dot, dotAt);
            r.addView(text(line, 15, INK, false), new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT,
                1));
            section.addView(r);
        }
    }

    // ---- What's new

    private void addNews(LinearLayout into) {
        boolean first = true;
        for (String raw : readAsset("whats_new.txt").split("\n")) {
            String line = raw.trim();
            if (line.isEmpty()) {
                continue;
            }
            if (first) {
                into.addView(title(line));
                first = false;
            } else if (line.startsWith("•")) {
                LinearLayout r = row();
                r.setGravity(Gravity.TOP);
                r.setPadding(0, dp(6), 0, dp(2));
                View dot = new View(this);
                GradientDrawable d = new GradientDrawable();
                d.setShape(GradientDrawable.OVAL);
                d.setColor(RED_LIGHT);
                dot.setBackground(d);
                LinearLayout.LayoutParams dotAt = new LinearLayout.LayoutParams(dp(7), dp(7));
                dotAt.setMargins(dp(2), dp(8), dp(12), 0);
                r.addView(dot, dotAt);
                r.addView(text(line.substring(1).trim(), 14, INK, false), new LinearLayout.LayoutParams(0,
                    ViewGroup.LayoutParams.WRAP_CONTENT, 1));
                into.addView(r);
            } else {
                TextView t = text(line, 16, RED_LIGHT, true);
                t.setPadding(0, dp(12), 0, dp(2));
                into.addView(t);
            }
        }
    }

    private void showNews() {
        LinearLayout c = card();
        addNews(c);
        page.addView(c);
    }

    private void showWhatsNewOnce() {
        SharedPreferences seen = getSharedPreferences("vr_whats_new", MODE_PRIVATE);
        if (version.equals(seen.getString("shown", ""))) {
            return;
        }
        seen.edit().putString("shown", version).apply();
        final Dialog dialog = new Dialog(this);
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE);
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setBackground(plate(PANEL, RED, 16));
        box.setPadding(dp(26), dp(20), dp(26), dp(18));
        TextView head = text("What's new", 13, RED_LIGHT, true);
        head.setLetterSpacing(0.12f);
        box.addView(head);
        LinearLayout words = new LinearLayout(this);
        words.setOrientation(LinearLayout.VERTICAL);
        words.setPadding(0, dp(4), 0, dp(14));
        addNews(words);
        ScrollView s = new ScrollView(this);
        s.addView(words);
        box.addView(s, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(430)));
        box.addView(primary("Got it", v -> dialog.dismiss()),
            new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(60)));
        dialog.setContentView(box);
        Window window = dialog.getWindow();
        if (window != null) {
            window.setBackgroundDrawable(new ColorDrawable(0));
            window.setLayout(dp(840), ViewGroup.LayoutParams.WRAP_CONTENT);
        }
        dialog.show();
    }

    // ---- Logs: the crash report first, then the VR log

    private void showLogs() {
        // everything in one file, to send when something goes wrong
        LinearLayout save = card();
        LinearLayout saveRow = row();
        LinearLayout saveWords = new LinearLayout(this);
        saveWords.setOrientation(LinearLayout.VERTICAL);
        saveWords.addView(title("Save the logs"));
        saveWords.addView(text("Everything in one file, \"" + LogExport.ALL + "\", in " + LogExport.where()
            + ": open it in the headset's Files app, or on a PC over USB. Send that file when something goes wrong."
            + ("1".equals(config.get(Options.LOGS_TO_DOWNLOADS)) ? " The launcher also copies it there by itself "
                + "(Options, Support)." : ""), 12, MUTED, false));
        saveRow.addView(saveWords, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        saveRow.addView(button("Save to Downloads", v -> saveInBackground(LogExport::saveAll)));
        save.addView(saveRow);
        page.addView(save);

        File report = CrashReport.reportFile(this);
        if (report.isFile()) {
            LinearLayout c = card(0xff1d0d14, RED);
            LinearLayout head = row();
            LinearLayout words = new LinearLayout(this);
            words.setOrientation(LinearLayout.VERTICAL);
            words.addView(text("Crash report", 19, RED_LIGHT, true));
            words.addView(text("How the game last stopped, written when the launcher opened after it. Over USB: "
                + "Android/data/" + getPackageName() + "/files/" + CrashReport.FILE, 12, MUTED, false));
            head.addView(words, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
            final String all = head(report, 256 << 10);
            head.addView(button("Copy", v -> copy("TASM2 Quest VR crash report", all)));
            LinearLayout.LayoutParams saveAt = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
            saveAt.leftMargin = dp(8);
            final long reportTime = report.lastModified();
            head.addView(button("Save to Downloads", v -> saveInBackground(c2 -> LogExport.saveCrash(c2, reportTime))),
                saveAt);
            LinearLayout.LayoutParams deleteAt = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
            deleteAt.leftMargin = dp(8);
            head.addView(button("Delete", v -> {
                CrashReport.delete(this);
                File record = CrashReport.nativeRecord(this);
                if (record != null) {
                    //noinspection ResultOfMethodCallIgnored
                    record.delete();
                }
                refreshNav();
                showTab(LOGS);
            }), deleteAt);
            c.addView(head);
            c.addView(gap(10));
            c.addView(mono(head(report, 48 << 10)));
            page.addView(c);
        }

        LinearLayout c = card();
        LinearLayout head = row();
        LinearLayout words = new LinearLayout(this);
        words.setOrientation(LinearLayout.VERTICAL);
        words.addView(title("The VR log"));
        words.addView(text("What the VR side did in a run. Over USB: Android/data/" + getPackageName()
            + "/files/vr_log.txt (the three runs before: vr_log_prev.txt, vr_log_prev2.txt, vr_log_prev3.txt).", 12,
            MUTED, false));
        head.addView(words, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        LinearLayout which = row();
        String[] runs = {"Last run", "Before", "2 before", "3 before"};
        for (int i = 0; i < runs.length; i++) {
            final int run = i;
            addWeighted(which, segment(runs[i], logRun == run, v -> {
                logRun = run;
                showTab(LOGS);
            }), 1);
        }
        head.addView(which, new LinearLayout.LayoutParams(dp(440), ViewGroup.LayoutParams.WRAP_CONTENT));
        c.addView(head);
        File log = CrashReport.newestLog(this);
        if (log != null && logRun > 0) {
            log = new File(log.getParentFile(), LOG_FILES[logRun]);
        }
        final String text = log == null ? "(none yet: play once)" : tail(log, 24 << 10);
        c.addView(gap(10));
        c.addView(mono(text));
        LinearLayout actions = row();
        actions.setPadding(0, dp(10), 0, 0);
        actions.addView(button("Copy", v -> copy("TASM2 Quest VR log", text)));
        LinearLayout.LayoutParams saveLogAt = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
            ViewGroup.LayoutParams.WRAP_CONTENT);
        saveLogAt.leftMargin = dp(8);
        final File shown = log;
        actions.addView(button("Save to Downloads", v -> saveInBackground(c2 -> shown == null || !shown.isFile() ? null
            : LogExport.save(c2, LOG_FILES[logRun], tail(shown, 4 << 20)))), saveLogAt);
        c.addView(actions);
        page.addView(c);
    }

    private interface Saver {
        String save(android.content.Context context);
    }

    /** A save to Downloads off the main thread, then a note of where it went. */
    private void saveInBackground(Saver saver) {
        final android.content.Context app = getApplicationContext();
        new Thread(() -> {
            String where;
            try {
                where = saver.save(app);
            } catch (Throwable e) {
                where = null;
            }
            final String done = where;
            handler.post(() -> Toast.makeText(this, done != null ? "Saved: " + done
                : "Could not save to Downloads (nothing to save, or no storage)", Toast.LENGTH_LONG).show());
        }, "vr-log-save").start();
    }

    private void copy(String label, String text) {
        ClipboardManager clip = (ClipboardManager) getSystemService(CLIPBOARD_SERVICE);
        if (clip != null) {
            clip.setPrimaryClip(ClipData.newPlainText(label, text));
            Toast.makeText(this, "Copied", Toast.LENGTH_SHORT).show();
        }
    }

    static String tail(File file, int bytes) {
        if (!file.isFile()) {
            return "(none yet: play once)";
        }
        try (RandomAccessFile in = new RandomAccessFile(file, "r")) {
            long length = in.length();
            long from = Math.max(0, length - bytes);
            byte[] data = new byte[(int) (length - from)];
            in.seek(from);
            in.readFully(data);
            return new String(data, StandardCharsets.UTF_8);
        } catch (IOException e) {
            return "(could not read: " + e.getMessage() + ")";
        }
    }

    static String head(File file, int bytes) {
        try (RandomAccessFile in = new RandomAccessFile(file, "r")) {
            int n = (int) Math.min(in.length(), bytes);
            byte[] data = new byte[n];
            in.readFully(data);
            String s = new String(data, StandardCharsets.UTF_8);
            return in.length() > bytes ? s + "\n... (the rest is in the file)" : s;
        } catch (IOException e) {
            return "(could not read: " + e.getMessage() + ")";
        }
    }

    // ---- About

    private void open(String url) {
        try {
            startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url)).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
        } catch (ActivityNotFoundException | SecurityException e) {
            Toast.makeText(this, "No browser could open " + url, Toast.LENGTH_LONG).show();
        }
    }

    private View linkTile(String name, String line, String url) {
        LinearLayout tile = new LinearLayout(this);
        tile.setOrientation(LinearLayout.VERTICAL);
        tile.setPadding(dp(16), dp(12), dp(16), dp(12));
        tile.setClickable(true);
        tile.setFocusable(true);
        tile.setBackground(states(plate(BUTTON, EDGE, 12), plate(BUTTON_HI, EDGE_HI, 12), plate(BUTTON_DOWN, RED, 12)));
        tile.setOnClickListener(v -> open(url));
        tile.addView(text(name + "  ↗", 15, INK, true));
        tile.addView(text(line, 12, MUTED, false));
        return tile;
    }

    private void showAbout() {
        LinearLayout about = card();
        about.addView(title("TASM2 Quest VR " + version));
        about.addView(body("The Amazing Spider-Man 2 (Gameloft, 2014) as a native Meta Quest VR game: the city in "
            + "stereo 3D around you, first person with your own hands, motion combat, web swinging from either hand, "
            + "the menus on a phone in your hand, vibration and comfort options. Everything the game needs is in "
            + "this one app."));
        about.addView(text("An unofficial, free fan port. Not affiliated with or endorsed by Gameloft, Marvel or Sony.",
            12, FAINT, false));
        page.addView(about);

        LinearLayout based = card(0xff1a1222, 0xff5a2333);
        based.addView(title("Built on The Amazing Spider-Man 2 Revived"));
        based.addView(body("RedMemories' project brings the game back on modern Android: its runtime runs the game's "
            + "original code, with their fixes and HD textures. Without it there would be no VR version. Thank you, "
            + "RedMemories."));
        based.addView(gap(8));
        based.addView(linkTile("The Amazing Spider-Man 2 Revived", "RedMemories on GitHub", REDMEMORIES_URL));
        page.addView(based);

        LinearLayout more = card();
        more.addView(title("More VR ports by moistman42069"));
        more.addView(gap(4));
        more.addView(linkTile("moistman42069 on GitHub", "Every project, releases and notes", PROFILE_URL));
        more.addView(gap(10));
        for (int i = 0; i < PORTS.length; i += 2) {
            LinearLayout pair = row();
            pair.setGravity(Gravity.TOP);
            for (int k = i; k < Math.min(i + 2, PORTS.length); k++) {
                LinearLayout.LayoutParams at = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1);
                at.rightMargin = k == i ? dp(10) : 0;
                at.bottomMargin = dp(10);
                pair.addView(linkTile(PORTS[k][1], PORTS[k][2], PROFILE_URL + "/" + PORTS[k][0]), at);
            }
            more.addView(pair);
        }
        page.addView(more);

        LinearLayout credits = card();
        credits.addView(title("Credits"));
        String[] blocks = readAsset("credits.txt").trim().split("\n\\s*\n");
        for (String block : blocks) {
            String[] lines = block.trim().split("\n", 2);
            boolean heading = lines.length == 2 && lines[0].length() < 60 && !lines[0].endsWith(".");
            if (heading) {
                TextView h = text(lines[0].trim(), 15, RED_LIGHT, true);
                h.setPadding(0, dp(10), 0, 0);
                credits.addView(h);
            }
            TextView t = body(heading ? lines[1].trim() : block.trim());
            Linkify.addLinks(t, Linkify.WEB_URLS);
            t.setLinkTextColor(0xff8fb2ff);
            t.setMovementMethod(LinkMovementMethod.getInstance());
            credits.addView(t);
        }
        LinearLayout actions = row();
        actions.setPadding(0, dp(12), 0, 0);
        actions.addView(button("Third-party notices", v -> showNotices()));
        credits.addView(actions);
        page.addView(credits);
    }

    private void showNotices() {
        final Dialog dialog = new Dialog(this);
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE);
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setBackground(plate(PANEL, EDGE_HI, 16));
        box.setPadding(dp(24), dp(20), dp(24), dp(18));
        box.addView(title("Third-party notices"));
        ScrollView s = new ScrollView(this);
        TextView t = body(readAsset("third_party_notices.txt").trim());
        s.addView(t);
        box.addView(s, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(380)));
        box.addView(button("Close", v -> dialog.dismiss()));
        dialog.setContentView(box);
        Window window = dialog.getWindow();
        if (window != null) {
            window.setBackgroundDrawable(new ColorDrawable(0));
            window.setLayout(dp(760), ViewGroup.LayoutParams.WRAP_CONTENT);
        }
        dialog.show();
    }

    private String readAsset(String name) {
        StringBuilder out = new StringBuilder();
        try (BufferedReader reader = new BufferedReader(new InputStreamReader(getAssets().open("vr/" + name),
            StandardCharsets.UTF_8))) {
            for (String line = reader.readLine(); line != null; line = reader.readLine()) {
                out.append(line).append('\n');
            }
        } catch (IOException e) {
            out.append("(").append(name).append(" is missing from this build)");
        }
        return out.toString();
    }
}
