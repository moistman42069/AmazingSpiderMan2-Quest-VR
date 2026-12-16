// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.moistman42069.tasm2revr.vr;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.Context;
import android.content.SharedPreferences;
import android.os.Build;

import java.io.BufferedReader;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStreamWriter;
import java.io.Writer;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/**
 * The launcher's crash report. When the game's process (":game") ended badly since the launcher last looked, it writes
 * vr_crash_report.txt (Android/data/<package>/files): when and why (Android's own exit record), the device, the native
 * crash's signal and backtrace with the game's last log lines (the tombstone Android keeps for the app, Android 12+), a
 * Java crash's stack (GameHooks' vr_java_crash.txt), the end of the VR log and the app's own logcat lines. Everything
 * here runs on a background thread and never throws.
 */
final class CrashReport {
    static final String FILE = "vr_crash_report.txt";
    private static final String PREFS = "vr_crash";
    private static final String GAME_PROCESS = ":game";

    private CrashReport() {}

    private static SharedPreferences prefs(Context context) {
        return context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    /** The banner's line, while a report has not been looked at; else null. */
    static String pending(Context context) {
        SharedPreferences p = prefs(context);
        return p.getBoolean("pending", false) ? p.getString("summary", "The game stopped last time.") : null;
    }

    static void dismiss(Context context) {
        prefs(context).edit().putBoolean("pending", false).apply();
    }

    /** Anything that ended before this moment is not reported (the launcher's own kill of a stale game, say). */
    static void markSeen(Context context, long millis) {
        SharedPreferences p = prefs(context);
        if (millis > p.getLong("seen", 0)) {
            p.edit().putLong("seen", millis).apply();
        }
    }

    static File reportFile(Context context) {
        return new File(GameHooks.folder(context), FILE);
    }

    static void delete(Context context) {
        //noinspection ResultOfMethodCallIgnored
        reportFile(context).delete();
        dismiss(context);
    }

    /** Looks for a new stop of the game and writes its report. True when one was written. */
    static boolean collect(Context context) {
        try {
            return collectOrThrow(context.getApplicationContext());
        } catch (Throwable e) {
            return false;
        }
    }

    private static boolean collectOrThrow(Context context) {
        SharedPreferences p = prefs(context);
        if (!p.contains("seen")) {
            // The first time the launcher opens: whatever happened before (an older version) is not this one's.
            p.edit().putLong("seen", System.currentTimeMillis()).apply();
            return false;
        }
        final long seen = p.getLong("seen", 0);
        ApplicationExitInfo exit = Build.VERSION.SDK_INT >= 30 ? newestExit(context, seen) : null;
        File javaCrash = new File(GameHooks.folder(context), GameHooks.JAVA_CRASH);
        boolean javaNew = javaCrash.isFile() && javaCrash.lastModified() > seen;
        File nativeRecord = nativeRecord(context);
        boolean nativeNew = nativeRecord != null && nativeRecord.lastModified() > seen;
        if (exit == null && !javaNew && !nativeNew) {
            return false;
        }
        long when = exit != null ? exit.getTimestamp()
            : javaNew ? javaCrash.lastModified() : nativeRecord.lastModified();
        StringBuilder r = new StringBuilder(64 << 10);
        String reason = exit != null ? reasonText(exit) : javaNew ? "a Java crash" : "a native crash";
        r.append("TASM2 Quest VR: crash report\n");
        r.append("The game stopped: ").append(stamp(when)).append('\n');
        r.append("Why: ").append(reason).append('\n');
        String where = "";
        if (exit != null) {
            r.append("Android's record: reason ").append(exit.getReason()).append(", status ").append(exit.getStatus())
                .append(", importance ").append(exit.getImportance()).append(", pid ").append(exit.getPid())
                .append(", memory ").append(exit.getRss() / 1024).append(" MB resident (")
                .append(exit.getPss() / 1024).append(" MB PSS)\n");
            if (exit.getDescription() != null) {
                r.append("Description: ").append(exit.getDescription()).append('\n');
            }
        }
        r.append("App: TASM2 Quest VR ").append(Updater.version(context)).append(" (").append(context.getPackageName())
            .append(")\n");
        r.append("Device: ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL).append(" (")
            .append(Build.DEVICE).append("), Android ").append(Build.VERSION.RELEASE).append(" (API ")
            .append(Build.VERSION.SDK_INT).append("), ").append(Build.DISPLAY).append('\n');

        if (exit != null) {
            byte[] trace = readTrace(exit, 8 << 20);
            if (trace != null && exit.getReason() == ApplicationExitInfo.REASON_CRASH_NATIVE) {
                StringBuilder native_ = new StringBuilder();
                where = tombstone(trace, native_);
                r.append("\n==== Native crash (the tombstone Android kept) ====\n").append(native_);
            } else if (trace != null) {
                r.append("\n==== Android's trace ====\n");
                r.append(new String(trace, 0, Math.min(trace.length, 48 << 10), StandardCharsets.UTF_8)).append('\n');
            }
        }
        if (nativeNew) {
            // the port's own record (core/crash.cpp): where it was, the fault, the call stack by module and offset
            String record = LauncherActivity.tail(nativeRecord, 64 << 10);
            r.append("\n==== Native crash record (vr_native_crash.txt) ====\n").append(record).append('\n');
            if (where.isEmpty()) {
                where = nativeWhere(record);
            }
        }
        if (javaNew) {
            r.append("\n==== Java crash (vr_java_crash.txt) ====\n").append(LauncherActivity.tail(javaCrash, 32 << 10))
                .append('\n');
            if (where.isEmpty()) {
                where = javaWhere(javaCrash);
            }
        }
        File log = newestLog(context);
        r.append("\n==== The VR log (end of ").append(log == null ? "vr_log.txt" : log.getName()).append(") ====\n");
        r.append(log == null ? "(no VR log: the game stopped before the VR side started)\n"
            : LauncherActivity.tail(log, 24 << 10)).append('\n');
        int pid = exit != null ? exit.getPid() : 0;
        List<String> lines = logcat(pid, 5000, true);
        if (lines.isEmpty()) {
            lines = logcat(pid, 4000, false);  // some systems refuse the crash buffer: the default ones then
        }
        r.append("\n==== logcat (this app's lines").append(pid > 0 ? ", pid " + pid : "").append(") ====\n");
        if (lines.isEmpty()) {
            r.append("(none kept)\n");
        }
        for (String line : lines) {
            r.append(line).append('\n');
        }

        write(reportFile(context), r.toString());
        boolean copied = "1".equals(new Config(context).get(Options.LOGS_TO_DOWNLOADS))
            && LogExport.saveCrash(context, when) != null;
        String summary = "The game stopped " + shortStamp(when) + ": " + reason + (where.isEmpty() ? "" : " (" + where
            + ")") + ". The report is in Logs" + (copied ? " and in " + LogExport.where() : "") + ".";
        p.edit().putLong("seen", Math.max(System.currentTimeMillis(), when)).putBoolean("pending", true)
            .putString("summary", summary).apply();
        return true;
    }

    // ---- Android's exit records (API 30+)

    private static ApplicationExitInfo newestExit(Context context, long seen) {
        ActivityManager am = (ActivityManager) context.getSystemService(Context.ACTIVITY_SERVICE);
        if (am == null) {
            return null;
        }
        List<ApplicationExitInfo> list = am.getHistoricalProcessExitReasons(context.getPackageName(), 0, 16);
        ApplicationExitInfo best = null;
        for (ApplicationExitInfo info : list) {
            String name = info.getProcessName();
            if (name == null || !name.endsWith(GAME_PROCESS) || info.getTimestamp() <= seen || !counts(info)) {
                continue;
            }
            if (best == null || info.getTimestamp() > best.getTimestamp()) {
                best = info;
            }
        }
        return best;
    }

    private static boolean counts(ApplicationExitInfo info) {
        boolean foreground = info.getImportance() <= ActivityManager.RunningAppProcessInfo.IMPORTANCE_FOREGROUND;
        switch (info.getReason()) {
            case ApplicationExitInfo.REASON_CRASH:
            case ApplicationExitInfo.REASON_CRASH_NATIVE:
            case ApplicationExitInfo.REASON_ANR:
            case ApplicationExitInfo.REASON_INITIALIZATION_FAILURE:
            case ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE:
                return true;
            case ApplicationExitInfo.REASON_LOW_MEMORY:
                return foreground;
            case ApplicationExitInfo.REASON_SIGNALED:
                return foreground && info.getStatus() != 9;  // 9: a plain kill (the system or the launcher)
            case ApplicationExitInfo.REASON_EXIT_SELF:
                return foreground && info.getStatus() != 0;
            default:
                return false;
        }
    }

    private static String reasonText(ApplicationExitInfo info) {
        switch (info.getReason()) {
            case ApplicationExitInfo.REASON_CRASH:
                return "a Java crash";
            case ApplicationExitInfo.REASON_CRASH_NATIVE:
                return "a native crash";
            case ApplicationExitInfo.REASON_ANR:
                return "it stopped responding (ANR)";
            case ApplicationExitInfo.REASON_INITIALIZATION_FAILURE:
                return "it could not start";
            case ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE:
                return "the system stopped it for using too much";
            case ApplicationExitInfo.REASON_LOW_MEMORY:
                return "the headset ran out of memory";
            case ApplicationExitInfo.REASON_SIGNALED:
                return "it was stopped by signal " + info.getStatus();
            case ApplicationExitInfo.REASON_EXIT_SELF:
                return "it quit with code " + info.getStatus();
            default:
                return "reason " + info.getReason();
        }
    }

    private static byte[] readTrace(ApplicationExitInfo info, int limit) {
        try (InputStream in = info.getTraceInputStream()) {
            if (in == null) {
                return null;
            }
            ByteArrayOutputStream out = new ByteArrayOutputStream(64 << 10);
            byte[] buf = new byte[64 << 10];
            for (int n = in.read(buf); n > 0 && out.size() < limit; n = in.read(buf)) {
                out.write(buf, 0, n);
            }
            return out.toByteArray();
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }

    // ---- The tombstone (Android 12+: protobuf, system/core/debuggerd/proto/tombstone.proto)

    /** A protobuf reader that skips what it does not know. */
    private static final class Pb {
        final byte[] b;
        int pos;
        final int end;
        int field;
        int wire;

        Pb(byte[] b, int pos, int end) {
            this.b = b;
            this.pos = pos;
            this.end = end;
        }

        boolean next() {
            if (pos >= end) {
                return false;
            }
            long tag = varint();
            field = (int) (tag >>> 3);
            wire = (int) (tag & 7);
            return true;
        }

        long varint() {
            long v = 0;
            for (int shift = 0; shift < 64; shift += 7) {
                if (pos >= end) {
                    throw new IllegalStateException("cut short");
                }
                int x = b[pos++] & 0xff;
                v |= (long) (x & 0x7f) << shift;
                if ((x & 0x80) == 0) {
                    return v;
                }
            }
            throw new IllegalStateException("bad varint");
        }

        private int length() {
            long n = varint();
            if (n < 0 || n > end - pos) {
                throw new IllegalStateException("bad length");
            }
            return (int) n;
        }

        long number() {
            if (wire == 0) {
                return varint();
            }
            int n = wire == 1 ? 8 : wire == 5 ? 4 : -1;
            if (n < 0 || pos + n > end) {
                skip();
                return 0;
            }
            long v = 0;
            for (int i = n - 1; i >= 0; i--) {
                v = (v << 8) | (b[pos + i] & 0xff);
            }
            pos += n;
            return v;
        }

        String string() {
            if (wire != 2) {
                skip();
                return "";
            }
            int n = length();
            String s = new String(b, pos, n, StandardCharsets.UTF_8);
            pos += n;
            return s;
        }

        Pb message() {
            if (wire != 2) {
                skip();
                return new Pb(b, 0, 0);
            }
            int n = length();
            Pb m = new Pb(b, pos, pos + n);
            pos += n;
            return m;
        }

        void skip() {
            switch (wire) {
                case 0: varint(); break;
                case 1: pos += 8; break;
                case 2: pos += length(); break;
                case 5: pos += 4; break;
                default: throw new IllegalStateException("wire type " + wire);
            }
            if (pos > end) {
                throw new IllegalStateException("cut short");
            }
        }
    }

    private static final class Frame {
        long relPc, functionOffset;
        String function = "", file = "";
    }

    private static final class ThreadInfo {
        long id;
        String name = "";
        final List<String> notes = new ArrayList<>();
        final List<Frame> frames = new ArrayList<>();
    }

    /** Writes the tombstone's useful parts to out; returns "SIGSEGV in libfoo.so" for the banner. */
    private static String tombstone(byte[] data, StringBuilder out) {
        try {
            Pb t = new Pb(data, 0, data.length);
            long tid = -1;
            String abort = "", fingerprint = "", signalName = "", codeName = "";
            long signal = 0, faultAddress = 0;
            boolean hasFault = false;
            List<String> causes = new ArrayList<>(), command = new ArrayList<>();
            List<ThreadInfo> threads = new ArrayList<>();
            ArrayDeque<String> logs = new ArrayDeque<>();
            while (t.next()) {
                switch (t.field) {
                    case 2: fingerprint = t.string(); break;
                    case 6: tid = t.number(); break;
                    case 9: command.add(t.string()); break;
                    case 10: {
                        Pb s = t.message();
                        while (s.next()) {
                            switch (s.field) {
                                case 1: signal = s.number(); break;
                                case 2: signalName = s.string(); break;
                                case 4: codeName = s.string(); break;
                                case 8: hasFault = s.number() != 0; break;
                                case 9: faultAddress = s.number(); break;
                                default: s.skip();
                            }
                        }
                        break;
                    }
                    case 14: abort = t.string(); break;
                    case 15: {
                        Pb c = t.message();
                        while (c.next()) {
                            if (c.field == 1) {
                                causes.add(c.string());
                            } else {
                                c.skip();
                            }
                        }
                        break;
                    }
                    case 16: {  // map<uint32, Thread>: entries {1: key, 2: value}
                        Pb entry = t.message();
                        while (entry.next()) {
                            if (entry.field == 2) {
                                threads.add(thread(entry.message()));
                            } else {
                                entry.skip();
                            }
                        }
                        break;
                    }
                    case 18: {
                        Pb buffer = t.message();
                        while (buffer.next()) {
                            if (buffer.field == 2) {
                                logs.addLast(logLine(buffer.message()));
                                if (logs.size() > 160) {
                                    logs.removeFirst();
                                }
                            } else {
                                buffer.skip();
                            }
                        }
                        break;
                    }
                    default: t.skip();
                }
            }
            if (!command.isEmpty()) {
                out.append("Process: ").append(String.join(" ", command)).append('\n');
            }
            if (!fingerprint.isEmpty()) {
                out.append("Build: ").append(fingerprint).append('\n');
            }
            out.append("Signal ").append(signal).append(' ').append(signalName)
                .append(codeName.isEmpty() ? "" : " (" + codeName + ")");
            if (hasFault) {
                out.append(", fault address 0x").append(Long.toHexString(faultAddress));
            }
            out.append('\n');
            if (!abort.isEmpty()) {
                out.append("Abort message: ").append(abort).append('\n');
            }
            for (String cause : causes) {
                out.append("Cause: ").append(cause).append('\n');
            }
            ThreadInfo crashed = null;
            for (ThreadInfo th : threads) {
                if (th.id == tid) {
                    crashed = th;
                }
            }
            String where = signalName;
            if (crashed != null) {
                out.append("\nThe thread that crashed: ").append(crashed.name).append(" (tid ").append(crashed.id)
                    .append(")\n");
                for (String note : crashed.notes) {
                    out.append("  note: ").append(note).append('\n');
                }
                int i = 0;
                for (Frame f : crashed.frames) {
                    if (i == 64) {
                        out.append("  ...\n");
                        break;
                    }
                    out.append(String.format(Locale.ROOT, "  #%02d pc %016x  %s", i, f.relPc, f.file));
                    if (!f.function.isEmpty()) {
                        out.append(" (").append(f.function).append('+').append(f.functionOffset).append(')');
                    }
                    out.append('\n');
                    i++;
                }
                if (!crashed.frames.isEmpty()) {
                    String file = crashed.frames.get(0).file;
                    int slash = file.lastIndexOf('/');
                    where = (where.isEmpty() ? "" : where + " in ") + (slash >= 0 ? file.substring(slash + 1) : file);
                }
            }
            if (!logs.isEmpty()) {
                out.append("\nIts last log lines:\n");
                for (String line : logs) {
                    out.append(line).append('\n');
                }
            }
            return where;
        } catch (RuntimeException e) {
            out.append("(the tombstone could not be read: ").append(e.getMessage()).append(")\n");
            return "";
        }
    }

    private static ThreadInfo thread(Pb m) {
        ThreadInfo th = new ThreadInfo();
        while (m.next()) {
            switch (m.field) {
                case 1: th.id = m.number(); break;
                case 2: th.name = m.string(); break;
                case 4: {
                    Pb f = m.message();
                    Frame frame = new Frame();
                    while (f.next()) {
                        switch (f.field) {
                            case 1: frame.relPc = f.number(); break;
                            case 4: frame.function = f.string(); break;
                            case 5: frame.functionOffset = f.number(); break;
                            case 6: frame.file = f.string(); break;
                            default: f.skip();
                        }
                    }
                    th.frames.add(frame);
                    break;
                }
                case 7: th.notes.add(m.string()); break;
                default: m.skip();
            }
        }
        return th;
    }

    private static String logLine(Pb m) {
        String stamp = "", tag = "", message = "";
        long pid = 0, tid = 0, priority = 0;
        while (m.next()) {
            switch (m.field) {
                case 1: stamp = m.string(); break;
                case 2: pid = m.number(); break;
                case 3: tid = m.number(); break;
                case 4: priority = m.number(); break;
                case 5: tag = m.string(); break;
                case 6: message = m.string(); break;
                default: m.skip();
            }
        }
        String level = priority >= 0 && priority < 8 ? String.valueOf("??VDIWEF".charAt((int) priority)) : "?";
        while (message.endsWith("\n")) {
            message = message.substring(0, message.length() - 1);
        }
        return stamp + " " + pid + " " + tid + " " + level + " " + tag + ": " + message;
    }

    // ---- The rest

    private static String javaWhere(File javaCrash) {
        String text = LauncherActivity.tail(javaCrash, 8 << 10);
        for (String line : text.split("\n")) {
            line = line.trim();
            if (!line.isEmpty() && !line.startsWith("TASM2") && !line.startsWith("thread:")
                && !Character.isDigit(line.charAt(0))) {
                return line.length() > 90 ? line.substring(0, 90) + "..." : line;
            }
        }
        return "";
    }

    /** The native crash record (core/crash.cpp), beside the VR log; null if there is none. */
    static File nativeRecord(Context context) {
        File best = null;
        File external = context.getExternalFilesDir(null);
        for (File folder : new File[] {external, context.getFilesDir()}) {
            if (folder == null) {
                continue;
            }
            File f = new File(folder, "vr_native_crash.txt");
            if (f.isFile() && (best == null || f.lastModified() > best.lastModified())) {
                best = f;
            }
        }
        return best;
    }

    /** The record's "the port was:" line and the module the fault was in, for the banner. */
    private static String nativeWhere(String record) {
        String port = "";
        String pc = "";
        for (String line : record.split("\n")) {
            String t = line.trim();
            if (t.startsWith("the port was: ")) {
                port = t.substring("the port was: ".length());
            } else if (pc.isEmpty() && t.startsWith("pc ")) {
                int at = t.indexOf("  ", 3);
                pc = at > 0 ? t.substring(at).trim() : t;
            }
        }
        String w = pc.isEmpty() ? port : port.isEmpty() ? pc : port + "; " + pc;
        return w.length() > 120 ? w.substring(0, 120) + "..." : w;
    }

    /** The VR log the game wrote last (external files, or the internal fallback the native log uses). */
    static File newestLog(Context context) {
        File best = null;
        File external = context.getExternalFilesDir(null);
        for (File folder : new File[] {external, context.getFilesDir()}) {
            if (folder == null) {
                continue;
            }
            File f = new File(folder, "vr_log.txt");
            if (f.isFile() && (best == null || f.lastModified() > best.lastModified())) {
                best = f;
            }
        }
        return best;
    }

    private static final String[] TAGS = {"TASM2VR", "DEBUG", "libc", "AndroidRuntime", "ASM", "OpenXR", "TASM2QuestVR"};

    /** This app's own logcat lines (an app reads only its own), those of the dead process or the tags that matter. */
    private static List<String> logcat(int pid, long timeoutMs, boolean crashBuffer) {
        final ArrayDeque<String> kept = new ArrayDeque<>();
        final String pidText = String.valueOf(pid);
        Process proc = null;
        try {
            proc = (crashBuffer
                ? new ProcessBuilder("logcat", "-d", "-v", "threadtime", "-b", "main", "-b", "system", "-b", "crash",
                    "-t", "6000")
                : new ProcessBuilder("logcat", "-d", "-v", "threadtime", "-t", "6000")).redirectErrorStream(true).start();
            final InputStream in = proc.getInputStream();
            Thread reader = new Thread(() -> {
                try (BufferedReader r = new BufferedReader(new InputStreamReader(in, StandardCharsets.UTF_8))) {
                    for (String line = r.readLine(); line != null; line = r.readLine()) {
                        if (wanted(line, pid > 0 ? pidText : null)) {
                            synchronized (kept) {
                                kept.addLast(line);
                                if (kept.size() > 400) {
                                    kept.removeFirst();
                                }
                            }
                        }
                    }
                } catch (IOException ignored) {
                    // what was read is kept
                }
            }, "vr-crash-logcat");
            reader.setDaemon(true);
            reader.start();
            reader.join(timeoutMs);
            if (reader.isAlive()) {
                proc.destroy();
                reader.join(500);
            }
        } catch (IOException | InterruptedException | RuntimeException e) {
            synchronized (kept) {
                kept.addLast("(logcat could not be read: " + e + ")");
            }
        } finally {
            if (proc != null) {
                proc.destroy();
            }
        }
        synchronized (kept) {
            return new ArrayList<>(kept);
        }
    }

    private static boolean wanted(String line, String pid) {
        // threadtime: "MM-DD HH:MM:SS.mmm  PID  TID L TAG     : message"
        String[] f = line.trim().split("\\s+", 6);
        if (f.length < 6) {
            return false;
        }
        if (pid != null && f[2].equals(pid)) {
            return true;
        }
        if (line.startsWith("logcat") || line.contains("logcat:")) {
            return true;  // logcat's own complaint (why nothing came)
        }
        for (String tag : TAGS) {
            if (f[5].startsWith(tag)) {
                return true;
            }
        }
        return false;
    }

    private static String stamp(long millis) {
        return new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.ROOT).format(new Date(millis));
    }

    private static String shortStamp(long millis) {
        return new SimpleDateFormat("d MMM, HH:mm", Locale.ENGLISH).format(new Date(millis));
    }

    private static void write(File file, String text) {
        try (Writer out = new OutputStreamWriter(new FileOutputStream(file), StandardCharsets.UTF_8)) {
            out.write(text);
        } catch (IOException ignored) {
            // the banner still says it stopped
        }
    }
}
