package dev.luciora.client.world;

import dev.luciora.bridge.DrawWriter;

import java.util.Arrays;

/**
 * Borrow layer storage until the corresponding draw. A layer may be appended in multiple submissions.
 */
final class ParticleCapture {
    private float[][] data = new float[4][];
    private int[][] metadata = new int[4][];
    private int[] sizes = new int[4];
    private int layers;
    private final float[] bounds = Bounds.empty();
    private int count;

    void clear() {
        Arrays.fill(data, 0, layers, null);
        Arrays.fill(metadata, 0, layers, null);
        Arrays.fill(bounds, 0, 3, Float.POSITIVE_INFINITY);
        Arrays.fill(bounds, 3, 6, Float.NEGATIVE_INFINITY);
        layers = 0;
        count = 0;
    }

    void append(float[] values, int[] attributes, int size) {
        if (layers == sizes.length) {
            data = Arrays.copyOf(data, layers * 2);
            metadata = Arrays.copyOf(metadata, layers * 2);
            sizes = Arrays.copyOf(sizes, layers * 2);
        }
        data[layers] = values;
        metadata[layers] = attributes;
        sizes[layers++] = size;
        count += size;
        for (int i = 0; i < size; i++) {
            include(bounds, values, i * 12);
        }
    }

    static void include(float[] bounds, float[] data, int offset) {
        double x = data[offset + 3];
        double y = data[offset + 4];
        double z = data[offset + 5];
        double w = data[offset + 6];
        double norm = x * x + y * y + z * z + w * w;
        double scale = Math.abs(data[offset + 7]);
        // The support radius is the sum of both projected half axes.
        expand(bounds, 0, data[offset], (Math.abs(w * w + x * x - y * y - z * z) + Math.abs(2 * (x * y - w * z))) * scale / norm);
        expand(bounds, 1, data[offset + 1], (Math.abs(2 * (x * y + w * z)) + Math.abs(w * w - x * x + y * y - z * z)) * scale / norm);
        expand(bounds, 2, data[offset + 2], (Math.abs(2 * (x * z - w * y)) + Math.abs(2 * (y * z + w * x))) * scale / norm);
    }

    private static void expand(float[] bounds, int axis, double center, double radius) {
        bounds[axis] = Math.min(bounds[axis], (float) (center - radius));
        bounds[axis + 3] = Math.max(bounds[axis + 3], (float) (center + radius));
    }

    boolean emit(DrawWriter writer, DrawWriter.Surface surface, int vertices) {
        if (surface.material().layout() != 3 || count * 4L != vertices || !Bounds.finite(bounds)) {
            return false;
        }
        for (int i = 0; i < layers; i++) {
            writer.particles(data[i], metadata[i], sizes[i]);
        }
        writer.instances(surface, DrawPolicy.REACTIVE, DrawWriter.Slice.EMPTY, 0, 0, DrawWriter.PARTICLE_INSTANCES, count, bounds);
        return true;
    }
}
