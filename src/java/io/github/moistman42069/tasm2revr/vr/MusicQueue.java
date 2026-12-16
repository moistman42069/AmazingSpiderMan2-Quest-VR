// SPDX-License-Identifier: GPL-3.0-or-later
package io.github.moistman42069.tasm2revr.vr;

import java.util.Random;

/**
 * The phone's music player's order (PhoneMusic.java plays it): which track comes next and before, with shuffle and
 * repeat as a phone has them. Plain Java (no Android): tools/test_phone.py runs tests/PhoneJavaTest.java on the PC.
 * <ul>
 * <li>Shuffle: every track once in a random order before any comes again; a new order then, never starting with the
 * track just played (no track twice in a row). Turned on while a track plays, that track stays first (no jump).</li>
 * <li>Repeat: 0 off (the end of the list stops the music), 1 all (it goes round), 2 one (the track again when it ends;
 * next and previous still move).</li>
 * <li>Previous a few seconds into a track restarts it (PhoneMusic's part); here it is the one before, round the end.</li>
 * </ul>
 * Not thread-safe: PhoneMusic uses it on its own thread only.
 */
final class MusicQueue {
    static final int REPEAT_OFF = 0, REPEAT_ALL = 1, REPEAT_ONE = 2;

    private final Random random;
    private int count;
    private int[] order = new int[0];
    private int pos = -1;  // where the current track is in `order` (-1 none)
    private boolean shuffle;
    private int repeat = REPEAT_ALL;

    MusicQueue(long seed) {
        random = new Random(seed);
    }

    int count() {
        return count;
    }

    boolean shuffle() {
        return shuffle;
    }

    int repeat() {
        return repeat;
    }

    /** The track playing or chosen (-1 none). */
    int current() {
        return pos >= 0 && pos < order.length ? order[pos] : -1;
    }

    /** A copy of the play order (track numbers). */
    int[] order() {
        return order.clone();
    }

    /** The list read again: `n` tracks, `keep` the one that was current in the new numbering (-1 none). */
    void setTracks(int n, int keep) {
        count = Math.max(0, n);
        rebuild(keep >= 0 && keep < count ? keep : -1);
    }

    void setShuffle(boolean on) {
        if (on == shuffle) {
            return;
        }
        shuffle = on;
        rebuild(current());
    }

    void setRepeat(int mode) {
        repeat = Math.max(REPEAT_OFF, Math.min(REPEAT_ONE, mode));
    }

    /** Repeat off, all, one, round again (the button). */
    int cycleRepeat() {
        setRepeat((repeat + 1) % 3);
        return repeat;
    }

    /**
     * A track chosen from the list: it plays now. Shuffled, it is taken out of its place and put right after the one that
     * was playing, so none of those still to come is passed over; in order, the order goes on from it.
     */
    int choose(int track) {
        int at = indexOf(order, track);
        if (at < 0) {
            return current();
        }
        if (!shuffle) {
            pos = at;
            return track;
        }
        if (at > pos) {
            System.arraycopy(order, pos + 1, order, pos + 2, at - pos - 1);
            pos++;
        } else if (at < pos) {
            System.arraycopy(order, at + 1, order, at, pos - at);
        }
        order[pos] = track;
        return track;
    }

    /** The first to play when nothing has played yet (or the current one). */
    int start() {
        if (count == 0) {
            return -1;
        }
        if (pos < 0) {
            pos = 0;
        }
        return order[pos];
    }

    /**
     * The next track: `ended` when the current one finished by itself (repeat applies), not when the player pressed
     * next. -1: nothing more (repeat off at the end of the list; nothing to play).
     */
    int next(boolean ended) {
        if (count == 0) {
            return -1;
        }
        if (pos < 0) {
            return start();
        }
        if (ended && repeat == REPEAT_ONE) {
            return order[pos];
        }
        if (pos + 1 < order.length) {
            pos++;
            return order[pos];
        }
        // the end of the order
        if (ended && repeat == REPEAT_OFF) {
            int last = order[pos];
            if (shuffle) {
                reshuffle(last);
            }
            pos = -1;
            return -1;
        }
        if (shuffle) {
            reshuffle(order[pos]);
        }
        pos = 0;
        return order[0];
    }

    /** The track before (round to the end of the order). */
    int previous() {
        if (count == 0) {
            return -1;
        }
        if (pos < 0) {
            return start();
        }
        pos = pos > 0 ? pos - 1 : order.length - 1;
        return order[pos];
    }

    private void rebuild(int keep) {
        order = new int[count];
        for (int i = 0; i < count; i++) {
            order[i] = i;
        }
        if (shuffle) {
            shuffleArray(order);
            if (keep >= 0) {
                // the playing track first, the rest after it in their random order
                int at = indexOf(order, keep);
                System.arraycopy(order, 0, order, 1, at);
                order[0] = keep;
            }
        }
        pos = keep >= 0 ? indexOf(order, keep) : -1;
    }

    // a new random order whose first track is not `last` (when there is another)
    private void reshuffle(int last) {
        shuffleArray(order);
        if (order.length > 1 && order[0] == last) {
            int swap = 1 + random.nextInt(order.length - 1);
            order[0] = order[swap];
            order[swap] = last;
        }
    }

    private void shuffleArray(int[] a) {
        for (int i = a.length - 1; i > 0; i--) {
            int j = random.nextInt(i + 1);
            int t = a[i];
            a[i] = a[j];
            a[j] = t;
        }
    }

    private static int indexOf(int[] a, int v) {
        for (int i = 0; i < a.length; i++) {
            if (a[i] == v) {
                return i;
            }
        }
        return -1;
    }
}
