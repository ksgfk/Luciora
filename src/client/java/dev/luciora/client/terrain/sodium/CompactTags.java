package dev.luciora.client.terrain.sodium;

import java.util.Arrays;

/** One stream per mesh builder, indexed by quad rather than vertex. */
public final class CompactTags {
    public static final int STRIDE = 16;
    private static final long UNIFORM = 4L << 16;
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
        int luciora$color(int vertex);
    }

    public static boolean constant(long[] tags) {
        if (tags.length == 0 || (tags.length & 1) != 0) {
            throw new IllegalArgumentException("Expected one pair of words per face");
        }
        for (int i = 2; i < tags.length; i += 2) {
            if (tags[i] != tags[0] || tags[i + 1] != tags[1]) {
                return false;
            }
        }
        return true;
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

    public void push(long tag, int a, int b, int c, int d) {
        if (count == values.length) {
            values = Arrays.copyOf(values, count * 2);
        }
        write(values, count, tag, a, b, c, d);
        count += 2;
    }

    private static void write(long[] out, int index, long tag, int a, int b, int c, int d) {
        if ((((a ^ b) | (a ^ c) | (a ^ d)) & 0xFFFFFF) == 0) {
            out[index] = tag | UNIFORM;
            out[index + 1] = a & 0xFFFFFF;
        } else {
            out[index] = tag & ~UNIFORM;
            out[index + 1] = rgb565(a) | rgb565(b) << 16 | rgb565(c) << 32 | rgb565(d) << 48;
        }
    }

    private static long rgb565(int color) {
        return (color >>> 3 & 31) | (color >>> 5 & 0x7E0) | (color >>> 8 & 0xF800);
    }

    /** Mixed-direction meshes collapse to Other only after the seven original buffers have been concatenated. */
    public static long[] merge(CompactTags[] builders, int[] segments, boolean mixed, int quads, Iterable<?> updates) {
        long[] tags = new long[quads * 2];
        int cursor = 0;
        for (int slot = 0; slot < 7; slot++) {
            if (!mixed && segments[slot * 2] == 0) {
                continue;
            }
            var stream = builders[mixed ? slot : segments[slot * 2 + 1]];
            if (!mixed && stream.count * 2 != segments[slot * 2]) {
                throw new IllegalStateException("Compact segment tag count mismatch");
            }
            System.arraycopy(stream.values, 0, tags, cursor, stream.count);
            cursor += stream.count;
        }
        if (updates == null && cursor != tags.length) {
            throw new IllegalStateException("Compact mesh tag count mismatch");
        }
        if (updates != null) {
            for (Object update : updates) {
                Split split = (Split) update;
                int index = split.luciora$writeToIndex();
                if (index != -1) {
                    // A split may interpolate any corner after copying the parent, including a formerly uniform quad.
                    write(tags, index * 2, split.luciora$tag(), split.luciora$color(0), split.luciora$color(1),
                            split.luciora$color(2), split.luciora$color(3));
                }
            }
        }
        return tags;
    }
}
