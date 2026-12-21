package dev.luciora.client.terrain;

import java.util.Arrays;
import java.util.IdentityHashMap;
import java.util.function.Consumer;

/** The render thread publishes the read set under the dispatcher lock. Workers may free allocations. */
public final class WorldGuard {
    private enum Phase { IDLE, PRE_WORLD, WORLD, AFTER_WORLD, UPLOADED }

    private final Consumer<String> diagnostic;
    private final IdentityHashMap<Object, Ranges> reads = new IdentityHashMap<>();
    private final IdentityHashMap<Object, Ranges> draws = new IdentityHashMap<>();
    private volatile Phase phase = Phase.IDLE;
    private boolean valid;
    private long errors;

    public WorldGuard(Consumer<String> diagnostic) {
        this.diagnostic = diagnostic;
    }

    public synchronized void begin() {
        if (phase != Phase.IDLE) {
            fail("Missing world frame end");
        }
        phase = Phase.PRE_WORLD;
        valid = true;
    }

    public synchronized void reference(Object heap, long offset, long size) {
        if (phase != Phase.PRE_WORLD || size <= 0 || offset < 0) {
            fail("Invalid terrain read");
            return;
        }
        reads.computeIfAbsent(heap, unused -> new Ranges()).add(offset, Math.addExact(offset, size));
    }

    public synchronized void extracted() {
        if (phase != Phase.PRE_WORLD) {
            fail("Unexpected terrain extraction");
        }
        phase = Phase.WORLD;
    }

    public synchronized void draw(Object buffer, long offset, long size) {
        if (phase != Phase.WORLD && phase != Phase.UPLOADED || size <= 0 || offset < 0) {
            fail("Invalid draw read");
            return;
        }
        draws.computeIfAbsent(buffer, unused -> new Ranges()).add(offset, Math.addExact(offset, size));
    }

    private boolean protecting() {
        Phase current = phase;
        return current != Phase.IDLE;
    }

    public void write(Object buffer, long offset, long size) {
        if (!protecting() || size <= 0) {
            return;
        }
        synchronized (this) {
            Ranges draw = draws.get(buffer);
            if (draw != null && draw.overlaps(offset, Math.addExact(offset, size))) {
                fail("Referenced draw buffer overwritten at " + offset + " length " + size);
            }
            Ranges ranges = reads.get(buffer);
            if (protecting() && ranges != null && ranges.overlaps(offset, Math.addExact(offset, size))) {
                fail("Referenced terrain allocation freed or overwritten during World at " + offset + " length " + size);
            }
        }
    }

    public synchronized void worldEnded() {
        if (phase != Phase.WORLD) {
            fail("Missing world extraction");
        }
        phase = Phase.AFTER_WORLD;
        for (Ranges ranges : reads.values()) {
            ranges.used = 0;
        }
    }

    /** Synchronous compilation can force multiple uploads after the frame graph. */
    public synchronized boolean upload() {
        if (phase == Phase.WORLD || phase == Phase.PRE_WORLD) {
            fail("Terrain upload before World completed");
        }
        if (phase != Phase.AFTER_WORLD) {
            return false;
        }
        phase = Phase.UPLOADED;
        return valid;
    }

    public synchronized void released(Object resource) {
        Ranges live = draws.remove(resource);
        if (live != null && live.used > 0) {
            fail("Referenced draw buffer closed during World");
        }
        Ranges removed = reads.remove(resource);
        if (protecting() && removed != null && removed.used > 0) {
            fail("Referenced terrain heap closed during World");
        }
    }

    public synchronized boolean end() {
        if (phase != Phase.UPLOADED) {
            fail("Missing post-world terrain upload");
        }
        for (Ranges ranges : draws.values()) {
            ranges.used = 0;
        }
        phase = Phase.IDLE;
        return valid;
    }

    public synchronized long errors() {
        return errors;
    }

    private void fail(String message) {
        valid = false;
        errors++;
        diagnostic.accept(message);
    }

    private static final class Ranges {
        private long[] intervals = new long[64];
        private int used;

        void add(long start, long end) {
            if (used == intervals.length) {
                intervals = Arrays.copyOf(intervals, used * 2);
            }
            intervals[used++] = start;
            intervals[used++] = end;
        }

        boolean overlaps(long start, long end) {
            for (int i = 0; i < used; i += 2) {
                if (start < intervals[i + 1] && intervals[i] < end) {
                    return true;
                }
            }
            return false;
        }
    }
}
