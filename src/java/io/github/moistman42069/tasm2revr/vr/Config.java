// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.moistman42069.tasm2revr.vr;

import android.content.Context;
import android.content.SharedPreferences;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStreamWriter;
import java.io.Writer;
import java.nio.charset.StandardCharsets;
import java.util.LinkedHashMap;
import java.util.Locale;
import java.util.Map;

/** The options as they are: files/vr_settings.txt (key=value) and RedMemories' "revived" preferences. */
final class Config {
    static final String FILE = "vr_settings.txt";
    private final Context context;
    private final Map<String, String> vr = new LinkedHashMap<>();

    Config(Context context) {
        this.context = context.getApplicationContext();
        reload();
    }

    private File file() {
        return new File(context.getFilesDir(), FILE);
    }

    // The launcher and the game (":game", its VR options in the headset) each change these: read again from the file
    // whenever the other process wrote it, never a stale copy written back over it.
    @SuppressWarnings("deprecation")
    private SharedPreferences revived() {
        return context.getSharedPreferences("revived", Context.MODE_MULTI_PROCESS);
    }

    void reload() {
        vr.clear();
        File f = file();
        if (!f.isFile()) {
            return;
        }
        try (BufferedReader in = new BufferedReader(new InputStreamReader(new FileInputStream(f), StandardCharsets.UTF_8))) {
            for (String line = in.readLine(); line != null; line = in.readLine()) {
                int eq = line.indexOf('=');
                if (eq > 0 && !line.startsWith("#")) {
                    vr.put(line.substring(0, eq).trim(), line.substring(eq + 1).trim());
                }
            }
        } catch (IOException ignored) {
            // the defaults then
        }
        migrateDefaults();  // (saved with the next change, or as the game starts)
    }

    String get(Options.Option option) {
        switch (option.store) {
            case REVIVED_BOOL:
                return revived().getBoolean(option.key, option.fallback.equals("1")) ? "1" : "0";
            case REVIVED_INT:
                return String.valueOf(revived().getInt(option.key, Integer.parseInt(option.fallback)));
            default:
                String v = vr.get(option.key);
                return v == null ? option.fallback : v;
        }
    }

    void set(Options.Option option, String value) throws IOException {
        switch (option.store) {
            case REVIVED_BOOL:
                revived().edit().putBoolean(option.key, value.equals("1")).commit();
                return;
            case REVIVED_INT:
                revived().edit().putInt(option.key, Integer.parseInt(value)).commit();
                return;
            default:
                vr.put(option.key, value);
                save();
        }
    }

    void step(Options.Option option, int dir) throws IOException {
        float v;
        try {
            v = Float.parseFloat(get(option));
        } catch (NumberFormatException e) {
            v = Float.parseFloat(option.fallback);
        }
        v = Math.max(option.min, Math.min(option.max, v + dir * option.step));
        set(option, format(v, option.step));
    }

    static String format(float v, float step) {
        if (step >= 1) {
            return String.valueOf(Math.round(v));
        }
        int places = step >= 0.1f ? 1 : 2;
        return String.format(Locale.ROOT, "%." + places + "f", v);
    }

    void recommended(String page) throws IOException {
        for (Options.Option o : Options.ALL) {
            if (o.page.equals(page)) {
                set(o, o.fallback);
            }
        }
    }

    /**
     * Before the game starts: every VR option written (the game reads the file), and the game's own preferences set
     * where the VR needs them: 60 fps (the VR side lifts the limiter; the headset paces the frames), full resolution
     * (the VR side sets the game's size), and on the first start motion blur off (comfort).
     */
    void writeForGame() throws IOException {
        migrateDefaults();
        for (Options.Option o : Options.ALL) {
            if (o.store == Options.Store.VR && !vr.containsKey(o.key)) {
                vr.put(o.key, o.fallback);
            }
        }
        save();
        SharedPreferences p = revived();
        SharedPreferences.Editor e = p.edit().putInt("resolution", 100).putInt("fps", 60);
        if (!p.contains("blur") || !p.getBoolean("vr_defaults", false)) {
            e.putInt("blur", Integer.parseInt(Options.MOTION_BLUR.fallback));
        }
        e.putBoolean("vr_defaults", true).commit();
    }

    // Values left at an earlier version's default move to the new default (Options.DEFAULT_CHANGES). 0.4.0: the old
    // "CPU and GPU boost" (boost=1/0) becomes the processor and graphics speeds (Boost, or Sustained high as off was).
    private void migrateDefaults() {
        int have = 0;
        try {
            have = Integer.parseInt(vr.getOrDefault("defaults", "0"));
        } catch (NumberFormatException ignored) {
            // 0: every change applies
        }
        if (have >= Options.DEFAULTS_VERSION) {
            return;
        }
        for (String[] c : Options.DEFAULT_CHANGES) {
            if (Integer.parseInt(c[3]) > have && c[1].equals(vr.get(c[0]))) {
                vr.put(c[0], c[2]);
            }
        }
        String boost = vr.remove("boost");
        if (boost != null) {
            String level = boost.equals("0") ? "2" : "3";
            vr.putIfAbsent(Options.CPU_LEVEL.key, level);
            vr.putIfAbsent(Options.GPU_LEVEL.key, level);
        }
        vr.put("defaults", String.valueOf(Options.DEFAULTS_VERSION));
    }

    private void save() throws IOException {
        File f = file();
        File tmp = new File(f.getPath() + ".tmp");
        try (Writer out = new OutputStreamWriter(new FileOutputStream(tmp), StandardCharsets.UTF_8)) {
            out.write("# TASM2 Quest VR options (the launcher writes this file)\n");
            for (Map.Entry<String, String> kv : vr.entrySet()) {
                out.write(kv.getKey() + "=" + kv.getValue() + "\n");
            }
        }
        if (!tmp.renameTo(f)) {
            throw new IOException("could not save " + f);
        }
    }
}
