package dev.luciora.client.terrain.sodium;

import java.util.Arrays;

/** One stream per mesh builder, indexed by quad rather than vertex. */
public final class CompactTags {
    private static final int[] BUCKETS = {0, 2, 4, 1, 3, 5, 6};
    private long[] values = new long[32];
    private int count;

    public interface Builder {
        CompactTags luciora$tags();
    }

    public interface Split {
        long luciora$tag();
        void luciora$tag(long value);
        int luciora$writeToIndex();
    }

    public static int bucket(int facing) {
        return BUCKETS[facing];
    }

    public static long pack(int id, int flags, int ao) {
        return ((long) ao << 32) | Integer.toUnsignedLong((flags << 16) | (id & 0xFFFF));
    }

    public void reset() {
        count = 0;
    }

    public void push(long tag) {
        if (count == values.length) {
            values = Arrays.copyOf(values, count * 2);
        }
        values[count++] = tag;
    }

    /** Mixed-direction meshes collapse to Other only after the seven original buffers have been concatenated. */
    public static long[] merge(CompactTags[] builders, int[] segments, boolean mixed, int quads, Iterable<?> updates) {
        long[] tags = new long[quads];
        int cursor = 0;
        for (int slot = 0; slot < 7; slot++) {
            if (!mixed && segments[slot * 2] == 0) {
                continue;
            }
            var stream = builders[mixed ? slot : segments[slot * 2 + 1]];
            if (!mixed && stream.count * 4 != segments[slot * 2]) {
                throw new IllegalStateException("Compact segment tag count mismatch");
            }
            System.arraycopy(stream.values, 0, tags, cursor, stream.count);
            cursor += stream.count;
        }
        if (updates == null && cursor != quads) {
            throw new IllegalStateException("Compact mesh tag count mismatch");
        }
        if (updates != null) {
            for (Object update : updates) {
                Split split = (Split) update;
                int index = split.luciora$writeToIndex();
                if (index != -1) {
                    tags[index] = split.luciora$tag();
                }
            }
        }
        return tags;
    }
}
