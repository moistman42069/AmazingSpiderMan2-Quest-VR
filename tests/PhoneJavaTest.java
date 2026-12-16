// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.moistman42069.tasm2revr.vr;

import java.util.HashSet;
import java.util.Random;
import java.util.Set;

/** The phone's plain Java parts on a PC (tools/test_phone.py): the music player's order and the synthesized sounds. */
public final class PhoneJavaTest {
    private static int failed;

    private static void check(boolean ok, String what) {
        if (!ok) {
            failed++;
            System.out.println("  FAILED: " + what);
        }
    }

    private static boolean isPermutation(MusicQueue q) {
        Set<Integer> seen = new HashSet<>();
        for (int t : q.order()) {
            seen.add(t);
        }
        return seen.size() == q.count() && q.order().length == q.count();
    }

    public static void main(String[] args) {
        // shuffled, every song plays once before any comes again, whatever is picked from the list on the way
        Random r = new Random(4);
        for (int run = 0; run < 3000; run++) {
            int n = 1 + r.nextInt(24);
            MusicQueue q = new MusicQueue(run);
            q.setTracks(n, -1);
            q.setShuffle(true);
            Set<Integer> played = new HashSet<>();
            int last = q.start();
            played.add(last);
            while (played.size() < n) {
                int t;
                if (r.nextInt(4) == 0) {
                    do {
                        t = r.nextInt(n);
                    } while (played.contains(t));
                    check(q.choose(t) == t && q.current() == t, "a picked song plays");
                } else {
                    t = q.next(true);
                }
                if (!played.add(t)) {
                    check(false, "a song came twice before every song had played (" + n + " songs)");
                    break;
                }
                check(isPermutation(q), "the order holds every song once");
                last = t;
            }
            int again = q.next(true);
            check(n == 1 || again != last, "no song twice in a row over the end of a shuffle");
        }
        // picking a song that has played keeps the order whole
        MusicQueue p = new MusicQueue(7);
        p.setTracks(10, -1);
        p.setShuffle(true);
        p.start();
        for (int i = 0; i < 6; i++) {
            p.next(true);
        }
        int old = p.order()[1];
        check(p.choose(old) == old && p.current() == old && isPermutation(p), "a song played before, picked again");
        check(p.choose(99) == old && p.choose(-1) == old, "a song that is not there changes nothing");
        // in order, and the three repeats
        MusicQueue q = new MusicQueue(1);
        check(q.start() == -1 && q.next(true) == -1 && q.previous() == -1, "no songs: nothing plays");
        q.setTracks(3, -1);
        check(q.start() == 0 && q.next(true) == 1 && q.choose(2) == 2 && q.next(true) == 0, "in order, round the end");
        check(q.previous() == 2, "the one before, round the start");
        q.setRepeat(MusicQueue.REPEAT_ONE);
        check(q.next(true) == 2 && q.next(false) == 0, "repeat one: again when it ends, on when asked");
        q.setRepeat(MusicQueue.REPEAT_OFF);
        q.choose(2);
        check(q.next(true) == -1, "repeat off: the end stops");
        // the sounds: there, not silent, not clipped
        for (String name : new String[] {"tap", "open", "close", "back", "unlock", "error", "phone_out", "phone_away",
                "shutter", "spidey_sense"}) {
            short[] s = SfxSynth.make(name);
            check(s != null && s.length > 200 && s.length % 2 == 0, name + " is there, in stereo");
            int peak = 0;
            for (int i = 0; s != null && i < s.length; i++) {
                peak = Math.max(peak, Math.abs(s[i]));
            }
            check(peak > 1000 && peak < 32767, name + ": peak " + peak);
        }
        System.out.println(failed == 0 ? "PhoneJavaTest: all cases hold" : "PhoneJavaTest: " + failed + " FAILED");
        System.exit(failed == 0 ? 0 : 1);
    }
}
