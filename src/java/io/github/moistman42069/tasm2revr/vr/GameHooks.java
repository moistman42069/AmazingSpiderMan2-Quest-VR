// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.moistman42069.tasm2revr.vr;

import android.app.Activity;
import android.content.Context;
import java.io.File;
import java.io.FileOutputStream;
import java.io.OutputStreamWriter;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.io.Writer;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

/**
 * Called by the game's activity first thing in its onCreate (build.py puts the call into GameActivity's smali), in the
 * game's own process (":game"). It keeps a record of a Java crash there, which the launcher shows the next time it
 * opens (LauncherActivity's crash report); native crashes come to the launcher from Android's own exit records.
 */
public final class GameHooks {
    static final String JAVA_CRASH = "vr_java_crash.txt";
    static final String STARTED = "vr_game_started.txt";

    private static volatile boolean installed;
    /** The game's application, for the headset's VR options (InGameOptions): set first thing in onCreate. */
    static volatile Context app;
    /**
     * 0.6.4 the stall watchdog: the uptime (ms) the game's thread was last in the port's frame (set by tasm2vr.cpp each
     * frame); 0 until the first.
     */
    static volatile long lastFrame;
    private static volatile boolean resumed;

    /** 0.6.4: a line into the VR log (tasm2vr.cpp registers it; before that, or without it, the line is dropped). */
    static native void note(String text);

    static void log(String text) {
        try {
            note(text);
        } catch (Throwable ignored) {
            // the native side is not there yet
        }
    }

    private GameHooks() {
    }

    public static void onCreate(Activity activity) {
        try {
            final Context app = activity.getApplicationContext();
            GameHooks.app = app;
            stamp(app);
            if (installed) {
                return;
            }
            installed = true;
            keepLogsCopied(activity, app);
            watchStalls(activity);
            final Thread.UncaughtExceptionHandler previous = Thread.getDefaultUncaughtExceptionHandler();
            Thread.setDefaultUncaughtExceptionHandler(new Thread.UncaughtExceptionHandler() {
                @Override
                public void uncaughtException(Thread thread, Throwable error) {
                    record(app, thread, error);
                    if (previous != null) {
                        previous.uncaughtException(thread, error);
                    } else {
                        android.os.Process.killProcess(android.os.Process.myPid());
                        System.exit(10);
                    }
                }
            });
        } catch (Throwable ignored) {
            // the game starts whatever happens here
        }
    }

    /**
     * 0.5.0: the logs in Download/TASM2 Quest VR kept up to date from the game itself (option "Logs in your Downloads",
     * LogExport.auto: only when they changed): every minute of play, and whenever the game is paused or left (the
     * headset taken off, the Quest menu). 0.4.0 copied them only from the launcher or a button, so a test's copy could
     * stop at the title screen.
     */
    private static void keepLogsCopied(Activity activity, final Context app) {
        Thread every = new Thread(new Runnable() {
            @Override
            public void run() {
                while (true) {
                    try {
                        Thread.sleep(60000);
                        LogExport.auto(app);
                    } catch (InterruptedException e) {
                        return;
                    } catch (Throwable ignored) {
                        // the next minute, then
                    }
                }
            }
        }, "tasm2vr-logs");
        every.setDaemon(true);
        every.setPriority(Thread.MIN_PRIORITY);
        every.start();
        activity.getApplication().registerActivityLifecycleCallbacks(new android.app.Application.ActivityLifecycleCallbacks() {
            @Override
            public void onActivityPaused(Activity a) {
                resumed = false;
                log("game: the activity paused (the headset off, the app left, or quitting)");
                Thread once = new Thread(new Runnable() {
                    @Override
                    public void run() {
                        try {
                            LogExport.auto(app);
                        } catch (Throwable ignored) {
                            // the minute's copy, then
                        }
                    }
                }, "tasm2vr-logs-pause");
                once.setPriority(Thread.MIN_PRIORITY);
                once.start();
            }

            @Override
            public void onActivityCreated(Activity a, android.os.Bundle b) {
            }

            @Override
            public void onActivityStarted(Activity a) {
            }

            @Override
            public void onActivityResumed(Activity a) {
                resumed = true;
                log("game: the activity resumed");
            }

            @Override
            public void onActivityStopped(Activity a) {
                log("game: the activity stopped");
            }

            @Override
            public void onActivitySaveInstanceState(Activity a, android.os.Bundle b) {
            }

            @Override
            public void onActivityDestroyed(Activity a) {
                log("game: the activity destroyed" + (a.isFinishing() ? " (finishing: the game quits)" : ""));
            }
        });
    }

    /**
     * 0.6.4 (the owner: the game froze when Meta's screen recording started; that run's log was gone): the window's
     * focus going and coming (the recorder, the Quest menu and the keyboard take it), and a game thread that stays out
     * of the port's frame over 4 s while the activity is resumed, said in the VR log with that thread's Java stack (where
     * it waits), once a stall, and when it comes back.
     */
    private static void watchStalls(Activity activity) {
        resumed = true;
        try {
            activity.getWindow().getDecorView().getViewTreeObserver().addOnWindowFocusChangeListener(
                new android.view.ViewTreeObserver.OnWindowFocusChangeListener() {
                    @Override
                    public void onWindowFocusChanged(boolean hasFocus) {
                        log("game: the window " + (hasFocus ? "has the focus again" : "lost the focus (a system window "
                            + "in front: the Quest menu, the recorder, the keyboard; the game goes on)"));
                    }
                });
        } catch (Throwable ignored) {
            // no focus lines then
        }
        Thread watch = new Thread(new Runnable() {
            @Override
            public void run() {
                long stallFrom = 0;
                while (true) {
                    try {
                        Thread.sleep(1000);
                        long last = lastFrame;
                        long now = android.os.SystemClock.uptimeMillis();
                        if (last <= 0) {
                            continue;
                        }
                        if (stallFrom != 0 && last >= stallFrom) {
                            log("game: the game's thread is back in the port's frame after " + (now - stallFrom) / 1000
                                + " s");
                            stallFrom = 0;
                        }
                        if (stallFrom == 0 && resumed && now - last > 4000) {
                            stallFrom = last;
                            log("game: the game's thread has been out of the port's frame for " + (now - last) / 1000
                                + " s with the activity resumed; where it is:" + glThreadStack());
                        }
                    } catch (InterruptedException e) {
                        return;
                    } catch (Throwable ignored) {
                        // the next second, then
                    }
                }
            }
        }, "tasm2vr-stall");
        watch.setDaemon(true);
        watch.setPriority(Thread.MIN_PRIORITY);
        watch.start();
    }

    private static String glThreadStack() {
        StringBuilder b = new StringBuilder();
        for (java.util.Map.Entry<Thread, StackTraceElement[]> e : Thread.getAllStackTraces().entrySet()) {
            String name = e.getKey().getName();
            if (name == null || !name.startsWith("GLThread")) {
                continue;
            }
            b.append("\n  thread ").append(name).append(" (").append(e.getKey().getState()).append(')');
            StackTraceElement[] s = e.getValue();
            for (int i = 0; i < s.length && i < 24; i++) {
                b.append("\n    at ").append(s[i]);
            }
        }
        return b.length() == 0 ? " (no GLThread found)" : b.toString();
    }

    static File folder(Context context) {
        File f = context.getExternalFilesDir(null);
        if (f == null || !(f.isDirectory() || f.mkdirs())) {
            f = context.getFilesDir();
        }
        return f;
    }

    private static String now() {
        return new SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.ROOT).format(new Date());
    }

    /** When the game last started, for the launcher (a crash before this is not this run's). */
    private static void stamp(Context context) {
        write(new File(folder(context), STARTED), now() + "\n" + System.currentTimeMillis() + "\n");
    }

    private static void record(Context context, Thread thread, Throwable error) {
        StringWriter trace = new StringWriter();
        error.printStackTrace(new PrintWriter(trace));
        write(new File(folder(context), JAVA_CRASH),
                "TASM2 Quest VR: the game stopped (Java)\n" + now() + "\n" + System.currentTimeMillis() + "\nthread: "
                        + thread.getName() + "\n\n" + trace + "\n");
    }

    private static void write(File file, String text) {
        try (Writer out = new OutputStreamWriter(new FileOutputStream(file), StandardCharsets.UTF_8)) {
            out.write(text);
        } catch (Throwable ignored) {
            // nowhere to keep it
        }
    }
}
