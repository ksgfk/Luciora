package dev.luciora.client.terrain;

import java.util.Arrays;
import java.util.IdentityHashMap;
import java.util.function.Consumer;

import dev.luciora.bridge.SceneFrameWriter.TerrainUploadPhase;

/** The render thread publishes the read set under the dispatcher lock. Workers may free allocations. */
public final class WorldGuard {
    private enum Phase { IDLE, AWAITING_UPLOAD, PRE_WORLD, WORLD, AFTER_WORLD, UPLOADED }

    private final Consumer<String> diagnostic;
    private final IdentityHashMap<Object, Ranges> reads = new IdentityHashMap<>();
    private final IdentityHashMap<Object, Ranges> draws = new IdentityHashMap<>();
    private Object first;
    private Object second;
    private Ranges firstRanges;
    private Ranges secondRanges;
    private volatile Phase phase = Phase.IDLE;
    private TerrainUploadPhase expected;
    private boolean valid;
    private long errors;
    private int heaps;
    private int tagPages;

    public WorldGuard(Consumer<String> diagnostic) {
        this.diagnostic = diagnostic;
    }

    public synchronized void begin(TerrainUploadPhase uploadPhase) {
        valid = true;
        if (phase != Phase.IDLE) {
            fail("Missing world frame end");
        }
        heaps = 0;
        tagPages = 0;
        expected = uploadPhase;
        phase = expected == TerrainUploadPhase.PRE_WORLD ? Phase.AWAITING_UPLOAD : Phase.PRE_WORLD;
    }

    public void reference(Object heap, long offset, long size) {
        reference(heap, offset, size, false);
    }

    public synchronized void reference(Object heap, long offset, long size, boolean tags) {
        if (phase != Phase.PRE_WORLD || size <= 0 || offset < 0) {
            fail("Invalid terrain read");
            return;
        }
        var ranges = ranges(heap);
        if (ranges.used == 0) {
            heaps++;
            if (tags) {
                tagPages++;
            }
        }
        ranges.add(offset, Math.addExact(offset, size));
    }

    private Ranges ranges(Object heap) {
        if (first == heap && firstRanges != null) {
            return firstRanges;
        }
        Ranges result = second == heap && secondRanges != null ? secondRanges : reads.computeIfAbsent(heap, unused -> new Ranges());
        second = first;
        secondRanges = firstRanges;
        first = heap;
        firstRanges = result;
        return result;
    }

    public synchronized int heaps() {
        return heaps;
    }

    public synchronized int tagPages() {
        return tagPages;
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
        if (expected == TerrainUploadPhase.PRE_WORLD) {
            phase = Phase.UPLOADED;
            return;
        }
        phase = Phase.AFTER_WORLD;
        clearReads();
    }

    private void clearReads() {
        if (reads.isEmpty()) {
            return;
        }
        for (Ranges ranges : reads.values()) {
            ranges.used = 0;
        }
    }

    /** Synchronous compilation can force multiple uploads after the frame graph. */
    public synchronized boolean upload(TerrainUploadPhase uploadPhase) {
        if (phase == Phase.IDLE) {
            return false;
        }
        if (expected != uploadPhase) {
            fail("Unexpected terrain upload phase");
            return false;
        }
        if (phase == Phase.AWAITING_UPLOAD) {
            phase = Phase.PRE_WORLD;
            return valid;
        }
        if (expected == TerrainUploadPhase.PRE_WORLD) {
            fail("Unexpected second pre-world terrain upload");
            return false;
        }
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
        if (resource == first || resource == second) {
            first = second = null;
            firstRanges = secondRanges = null;
        }
        Ranges removed = reads.remove(resource);
        if (protecting() && removed != null && removed.used > 0) {
            fail("Referenced terrain heap closed during World");
        }
    }

    public synchronized boolean end() {
        if (phase != Phase.UPLOADED) {
            fail("Missing terrain upload or world end");
        }
        if (expected == TerrainUploadPhase.PRE_WORLD || phase != Phase.UPLOADED) {
            clearReads();
        }
        if (!draws.isEmpty()) {
            for (Ranges ranges : draws.values()) {
                ranges.used = 0;
            }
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

        private long minStart;
        private long maxEnd;
        private boolean dirty;

        void add(long start, long end) {
            if (used == 0) {
                minStart = start;
                maxEnd = end;
                dirty = false;
            } else {
                minStart = Math.min(minStart, start);
                maxEnd = Math.max(maxEnd, end);
                if (intervals[used - 1] == start) {
                    intervals[used - 1] = end;
                    return;
                }
                if (intervals[0] == end) {
                    intervals[0] = start;
                    return;
                }
                dirty |= start < intervals[used - 1];
            }
            if (used == intervals.length) {
                intervals = Arrays.copyOf(intervals, used * 2);
            }
            intervals[used++] = start;
            intervals[used++] = end;
        }

        boolean overlaps(long start, long end) {
            if (used == 0 || end <= minStart || start >= maxEnd) {
                return false;
            }
            if (dirty) {
                merge();
            }
            int low = 0;
            int high = used / 2;
            while (low < high) {
                int mid = (low + high) >>> 1;
                if (intervals[mid * 2 + 1] <= start) {
                    low = mid + 1;
                } else {
                    high = mid;
                }
            }
            return low * 2 < used && intervals[low * 2] < end;
        }

        // Sort pairs by start without allocating a comparator or a scratch array.
        private void merge() {
            for (int parent = used / 4 - 1; parent >= 0; parent--) {
                sift(parent, used / 2);
            }
            for (int last = used / 2 - 1; last > 0; last--) {
                swap(0, last);
                sift(0, last);
            }
            int out = 2;
            for (int i = 2; i < used; i += 2) {
                if (intervals[i] <= intervals[out - 1]) {
                    intervals[out - 1] = Math.max(intervals[out - 1], intervals[i + 1]);
                } else {
                    intervals[out++] = intervals[i];
                    intervals[out++] = intervals[i + 1];
                }
            }
            used = out;
            dirty = false;
        }

        private void sift(int root, int count) {
            while (root * 2 + 1 < count) {
                int child = root * 2 + 1;
                if (child + 1 < count && intervals[child * 2] < intervals[child * 2 + 2]) {
                    child++;
                }
                if (intervals[root * 2] >= intervals[child * 2]) {
                    return;
                }
                swap(root, child);
                root = child;
            }
        }

        private void swap(int a, int b) {
            for (int i = 0; i < 2; i++) {
                long value = intervals[a * 2 + i];
                intervals[a * 2 + i] = intervals[b * 2 + i];
                intervals[b * 2 + i] = value;
            }
        }
    }
}
