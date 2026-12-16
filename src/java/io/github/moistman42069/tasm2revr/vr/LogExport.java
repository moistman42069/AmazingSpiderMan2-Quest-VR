// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.moistman42069.tasm2revr.vr;

import android.content.ContentResolver;
import android.content.ContentValues;
import android.content.Context;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.net.Uri;
import android.os.Build;
import android.os.Environment;
import android.provider.MediaStore;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

/**
 * The logs where the headset's Files app sees them: Download/TASM2 Quest VR (Android's shared Downloads, no permission
 * needed: MediaStore). "TASM2 Quest VR - logs.txt" holds everything at once (the crash report, the native crash
 * record, the Java crash, the VR log of the last run and of the run before), rewritten when they change; each crash
 * report is also kept on its own, by its time. The launcher does it by itself (option "logs_to_downloads", on) and the
 * Logs page's buttons do it at once.
 */
final class LogExport {
    static final String FOLDER = "TASM2 Quest VR";
    static final String ALL = "TASM2 Quest VR - logs.txt";
    private static final String PREFS = "vr_log_export";

    private LogExport() {}

    /** Where the files go, as the Files app shows it. */
    static String where() {
        return "Download/" + FOLDER;
    }

    /** Writes `text` to Download/TASM2 Quest VR/`name` (replacing a file of that name the app made). Null: failed. */
    static String save(Context context, String name, String text) {
        byte[] data = text.getBytes(StandardCharsets.UTF_8);
        try {
            if (Build.VERSION.SDK_INT >= 29) {
                return saveMediaStore(context, name, data) ? where() + "/" + name : null;
            }
            File dir = new File(Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS), FOLDER);
            if (!dir.isDirectory() && !dir.mkdirs()) {
                return null;
            }
            try (OutputStream out = new FileOutputStream(new File(dir, name))) {
                out.write(data);
            }
            return where() + "/" + name;
        } catch (Throwable e) {
            return null;
        }
    }

    private static boolean saveMediaStore(Context context, String name, byte[] data) throws IOException {
        ContentResolver resolver = context.getContentResolver();
        Uri collection = MediaStore.Downloads.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY);
        String relative = Environment.DIRECTORY_DOWNLOADS + "/" + FOLDER + "/";
        Uri target = null;
        try (Cursor c = resolver.query(collection, new String[] {MediaStore.MediaColumns._ID},
                MediaStore.MediaColumns.RELATIVE_PATH + "=? AND " + MediaStore.MediaColumns.DISPLAY_NAME + "=? AND "
                    + MediaStore.MediaColumns.OWNER_PACKAGE_NAME + "=?",  // (one an earlier install left cannot be written)
                new String[] {relative, name, context.getPackageName()}, null)) {
            if (c != null && c.moveToFirst()) {
                target = Uri.withAppendedPath(collection, String.valueOf(c.getLong(0)));
            }
        } catch (RuntimeException ignored) {
            // a new one, then
        }
        boolean fresh = target == null;
        if (fresh) {
            ContentValues values = new ContentValues();
            values.put(MediaStore.MediaColumns.DISPLAY_NAME, name);
            values.put(MediaStore.MediaColumns.MIME_TYPE, "text/plain");
            values.put(MediaStore.MediaColumns.RELATIVE_PATH, relative);
            values.put(MediaStore.MediaColumns.IS_PENDING, 1);
            target = resolver.insert(collection, values);
            if (target == null) {
                return false;
            }
        }
        try (OutputStream out = resolver.openOutputStream(target, "wt")) {
            if (out == null) {
                return false;
            }
            out.write(data);
        }
        if (fresh) {
            ContentValues done = new ContentValues();
            done.put(MediaStore.MediaColumns.IS_PENDING, 0);
            resolver.update(target, done, null, null);
        }
        return true;
    }

    /** Everything in one text: the crash report, the native and Java crash records, the two VR logs. */
    static String everything(Context context) {
        StringBuilder b = new StringBuilder(256 << 10);
        b.append("TASM2 Quest VR ").append(Updater.version(context)).append(": logs, saved ")
            .append(new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.ROOT).format(new Date())).append('\n');
        b.append("Device: ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL).append(", Android ")
            .append(Build.VERSION.RELEASE).append(" (API ").append(Build.VERSION.SDK_INT).append(")\n");
        // A crash record stays on the headset until the next crash: one written by an earlier version is said to be
        // old and goes after the logs, so it is never read as this version's crash (0.5.1's logs began with 0.3.0's).
        String version = Updater.version(context);
        File[] crashes = {CrashReport.reportFile(context), CrashReport.nativeRecord(context),
            new File(GameHooks.folder(context), GameHooks.JAVA_CRASH)};
        String[] titles = {"The crash report", "The native crash record (vr_native_crash.txt)",
            "The Java crash (vr_java_crash.txt)"};
        int[] sizes = {256 << 10, 128 << 10, 64 << 10};
        String[] old = new String[crashes.length];
        for (int i = 0; i < crashes.length; i++) {
            old[i] = oldCrash(crashes[i], version);
            if (old[i] == null) {
                section(b, titles[i], crashes[i], sizes[i]);
            }
        }
        // 0.6.0: a long run's log keeps its start too (the settings, the hooks, the runtime's "aot:" lines) with its
        // end, the middle left out past 4 MB (the whole is vr_log.txt in the app's files)
        File log = CrashReport.newestLog(context);
        sectionHeadTail(b, "The VR log, last run (vr_log.txt)", log, 1 << 20, 3 << 20);
        sectionHeadTail(b, "The VR log, the run before (vr_log_prev.txt)",
            log == null ? null : new File(log.getParentFile(), "vr_log_prev.txt"), 256 << 10, 768 << 10);
        // 0.6.4: the two runs before that too (a frozen run then two quick launches lost its log until 0.6.3)
        sectionHeadTail(b, "The VR log, two runs before (vr_log_prev2.txt)",
            log == null ? null : new File(log.getParentFile(), "vr_log_prev2.txt"), 128 << 10, 384 << 10);
        sectionHeadTail(b, "The VR log, three runs before (vr_log_prev3.txt)",
            log == null ? null : new File(log.getParentFile(), "vr_log_prev3.txt"), 128 << 10, 384 << 10);
        for (int i = 0; i < crashes.length; i++) {
            if (old[i] != null) {
                section(b, titles[i] + ": OLD, " + old[i], crashes[i], sizes[i]);
            }
        }
        return b.toString();
    }

    /**
     * Null if the crash file is missing or was written by this version; else why it is old ("from 0.3.0, written
     * 2026-12-13 23:29, not this version 0.5.2"). The report says "App: TASM2 Quest VR 0.3.0 (...)", the native record
     * "TASM2 Quest VR 0.3.0, libtasm2.so build ...".
     */
    static String oldCrash(File f, String version) {
        if (f == null || !f.isFile()) {
            return null;
        }
        String head = LauncherActivity.head(f, 2048);
        java.util.regex.Matcher m =
            java.util.regex.Pattern.compile("TASM2 Quest VR (\\d+\\.\\d+\\.\\d+)").matcher(head);
        String from = m.find() ? m.group(1) : null;
        if (from == null || from.equals(version)) {
            return null;
        }
        String when = new SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.ROOT).format(new Date(f.lastModified()));
        return "from " + from + ", written " + when + ", not this version " + version;
    }

    private static void section(StringBuilder b, String title, File f, int bytes) {
        b.append("\n==================== ").append(title).append(" ====================\n");
        if (f == null || !f.isFile()) {
            b.append("(none)\n");
            return;
        }
        b.append(LauncherActivity.tail(f, bytes)).append('\n');
    }

    /** A file's first headBytes and last tailBytes, the middle left out (said) when it is longer than both. */
    private static void sectionHeadTail(StringBuilder b, String title, File f, int headBytes, int tailBytes) {
        b.append("\n==================== ").append(title).append(" ====================\n");
        if (f == null || !f.isFile()) {
            b.append("(none)\n");
            return;
        }
        try (java.io.RandomAccessFile in = new java.io.RandomAccessFile(f, "r")) {
            long length = in.length();
            if (length <= (long) headBytes + tailBytes) {
                byte[] all = new byte[(int) length];
                in.readFully(all);
                b.append(new String(all, StandardCharsets.UTF_8)).append('\n');
                return;
            }
            byte[] head = new byte[headBytes];
            in.readFully(head);
            byte[] tail = new byte[tailBytes];
            in.seek(length - tailBytes);
            in.readFully(tail);
            b.append(new String(head, StandardCharsets.UTF_8))
                .append("\n\n... (").append(length - headBytes - tailBytes)
                .append(" bytes of the middle left out here: the whole log is ").append(f.getName())
                .append(" in the app's files) ...\n\n")
                .append(new String(tail, StandardCharsets.UTF_8)).append('\n');
        } catch (IOException e) {
            b.append("(could not read: ").append(e.getMessage()).append(")\n");
        }
    }

    /** Saves everything (ALL). Null: failed. */
    static String saveAll(Context context) {
        return save(context, ALL, everything(context));
    }

    /** A crash report, kept on its own by its time (and everything again). */
    static String saveCrash(Context context, long when) {
        File report = CrashReport.reportFile(context);
        if (!report.isFile()) {
            return null;
        }
        String name = "TASM2 Quest VR - crash " + new SimpleDateFormat("yyyy-MM-dd HH-mm-ss", Locale.ROOT)
            .format(new Date(when)) + ".txt";
        String saved = save(context, name, LauncherActivity.tail(report, 1 << 20));
        saveAll(context);
        return saved;
    }

    /** The automatic copy when the logs changed since the last one (the launcher's resume). */
    static void auto(Context context) {
        if (!"1".equals(new Config(context).get(Options.LOGS_TO_DOWNLOADS))) {
            return;
        }
        SharedPreferences p = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        long newest = 0;
        File log = CrashReport.newestLog(context);
        for (File f : new File[] {log, CrashReport.reportFile(context), CrashReport.nativeRecord(context),
                new File(GameHooks.folder(context), GameHooks.JAVA_CRASH)}) {
            if (f != null && f.isFile()) {
                newest = Math.max(newest, f.lastModified());
            }
        }
        if (newest == 0 || newest <= p.getLong("copied", 0)) {
            return;
        }
        if (saveAll(context) != null) {
            p.edit().putLong("copied", newest).apply();
        }
    }
}
