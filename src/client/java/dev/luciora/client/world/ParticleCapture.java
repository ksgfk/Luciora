package dev.luciora.client.world;

import java.util.ArrayList;

import dev.luciora.bridge.DrawWriter;

/** Borrow layer storage until the corresponding draw. A layer may be appended in multiple submissions. */
final class ParticleCapture {
    private record Layer(float[] values, int[] attributes, int count) {
    }

    private final ArrayList<Layer> layers = new ArrayList<>();
    private final float[] bounds = Bounds.empty();
    private int count;

    void append(float[] values, int[] attributes, int size) {
        layers.add(new Layer(values, attributes, size));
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
        for (Layer layer : layers) {
            writer.particles(layer.values, layer.attributes, layer.count);
        }
        writer.instances(surface, DrawPolicy.REACTIVE, DrawWriter.Slice.EMPTY, 0, 0, DrawWriter.PARTICLE_INSTANCES, count, bounds);
        return true;
    }
}
