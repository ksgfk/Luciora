package dev.luciora.client.world;

final class Bounds {
    private Bounds() {
    }

    static float[] empty() {
        return new float[]{Float.POSITIVE_INFINITY, Float.POSITIVE_INFINITY, Float.POSITIVE_INFINITY,
                Float.NEGATIVE_INFINITY, Float.NEGATIVE_INFINITY, Float.NEGATIVE_INFINITY};
    }

    static void include(float[] bounds, float[] other) {
        for (int i = 0; i < 3; i++) {
            bounds[i] = Math.min(bounds[i], other[i]);
            bounds[i + 3] = Math.max(bounds[i + 3], other[i + 3]);
        }
    }

    static boolean finite(float[] values) {
        for (float value : values) {
            if (!Float.isFinite(value)) {
                return false;
            }
        }
        return true;
    }

    /** Arvo's affine interval transform. Reflections and nonuniform scales are allowed. */
    static void transform(float[] local, float[] matrix, float[] result) {
        for (int row = 0; row < 3; row++) {
            float low = matrix[12 + row];
            float high = low;
            for (int axis = 0; axis < 3; axis++) {
                float a = matrix[4 * axis + row] * local[axis];
                float b = matrix[4 * axis + row] * local[axis + 3];
                low += Math.min(a, b);
                high += Math.max(a, b);
            }
            result[row] = low;
            result[row + 3] = high;
        }
    }
}
