package dev.luciora.client.terrain;

import static java.lang.foreign.ValueLayout.JAVA_INT_UNALIGNED;

import java.lang.foreign.MemorySegment;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;

/**
 * Matches terrain.vsh. Only the face prefix is mutable after the builder has finished.
 */
public final class FaceBuckets {
    private static final int HEADER = 32;
    private static final int BAKED = 128;
    private static final int OTHER = 6;
    private static final ThreadLocal<int[]> CURSORS = ThreadLocal.withInitial(() -> new int[7]);

    private FaceBuckets() {
    }

    /**
     * The builder owns a freshly reserved, writable 32-byte face at this address.
     */
    public static long initialize(long header) {
        return initialize(header, 0, 0xFFFF_FFFF);
    }

    static long initialize(long header, int materialAndFlags, int ao) {
        MemorySegment face = MemorySegment.ofAddress(header).reinterpret(HEADER);
        face.set(JAVA_INT_UNALIGNED, 24, materialAndFlags);
        face.set(JAVA_INT_UNALIGNED, 28, ao);
        return header;
    }

    public static float[] emptyBounds() {
        float[] bounds = new float[6];
        Arrays.fill(bounds, 0, 3, Float.POSITIVE_INFINITY);
        Arrays.fill(bounds, 3, 6, Float.NEGATIVE_INFINITY);
        return bounds;
    }

    /**
     * Returns seven (start, count) pairs. Translucent layers keep their original draw order.
     */
    public static int[] analyze(ByteBuffer buffer, int faces, boolean solid, float[] bounds) {
        ByteBuffer data = buffer.slice().order(ByteOrder.nativeOrder());
        int dictionary = Math.multiplyExact(faces, HEADER);
        int bytes = data.remaining() - dictionary;
        if (faces <= 0 || bytes <= 0 || bytes % BAKED != 0 || bytes / BAKED > faces) {
            throw new IllegalArgumentException("Invalid terrain dictionary size");
        }
        int[] ranges = new int[14];
        for (int header = 0; header < dictionary; header += HEADER) {
            int index = data.getInt(header + 20);
            if (index < 0 || index >= bytes / BAKED) {
                throw new IllegalArgumentException("Invalid baked quad index " + index);
            }
            int quad = dictionary + index * BAKED;
            int packed = data.getInt(header);
            for (int axis = 0; axis < 3; axis++) {
                float grid = ((packed & 255) - 7) / 15.0F;
                packed >>>= 8;
                for (int corner = 0; corner < 4; corner++) {
                    float coord = grid + data.getFloat(quad + corner * 32 + axis * 4);
                    bounds[axis] = Math.min(bounds[axis], coord);
                    bounds[axis + 3] = Math.max(bounds[axis + 3], coord);
                }
            }
            int bucket = solid ? direction(data, quad) : OTHER;
            ranges[bucket * 2 + 1]++;
        }
        if (solid) {
            partition(data, dictionary, ranges);
        }
        return ranges;
    }

    // Both triangles must lie in the same axis plane with consistent nonzero winding.
    private static int direction(ByteBuffer data, int quad) {
        for (int axis = 0; axis < 3; axis++) {
            int p = quad + axis * 4;
            float plane = data.getFloat(p);
            if (plane != data.getFloat(p + 32) || plane != data.getFloat(p + 64) || plane != data.getFloat(p + 96)) {
                continue;
            }
            int u = quad + (axis + 1) % 3 * 4;
            int v = quad + (axis + 2) % 3 * 4;
            double x = data.getFloat(u);
            double y = data.getFloat(v);
            double dx = data.getFloat(u + 64) - x;
            double dy = data.getFloat(v + 64) - y;
            double first = (data.getFloat(u + 32) - x) * dy - (data.getFloat(v + 32) - y) * dx;
            double second = dx * (data.getFloat(v + 96) - y) - dy * (data.getFloat(u + 96) - x);
            if (first > 0 && second > 0) {
                return axis * 2;
            }
            if (first < 0 && second < 0) {
                return axis * 2 + 1;
            }
            return OTHER;
        }
        return OTHER;
    }

    private static void partition(ByteBuffer data, int dictionary, int[] ranges) {
        int[] next = CURSORS.get();
        int start = 0;
        for (int bucket = 0; bucket < 7; bucket++) {
            next[bucket] = start;
            ranges[bucket * 2] = start;
            start += ranges[bucket * 2 + 1];
        }
        // Slots before each cursor already belong to that bucket, including incoming swaps.
        for (int bucket = 0; bucket < 7; bucket++) {
            int end = ranges[bucket * 2] + ranges[bucket * 2 + 1];
            while (next[bucket] < end) {
                int from = next[bucket] * HEADER;
                int target = direction(data, dictionary + data.getInt(from + 20) * BAKED);
                int to = next[target]++ * HEADER;
                if (from != to) {
                    for (int i = 0; i < HEADER; i += Long.BYTES) {
                        long temp = data.getLong(from + i);
                        data.putLong(from + i, data.getLong(to + i));
                        data.putLong(to + i, temp);
                    }
                }
            }
        }
    }
}
