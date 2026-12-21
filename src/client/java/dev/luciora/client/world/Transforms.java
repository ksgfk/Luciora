package dev.luciora.client.world;

import java.util.ArrayDeque;
import java.util.HashMap;

import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import net.minecraft.client.renderer.DynamicGpuData;
import org.joml.Matrix4f;
import org.joml.Matrix4fc;

/** The ring can grow mid-frame. Both the backing buffer and the byte range are part of the key. */
public final class Transforms {
    private static final HashMap<GpuBufferSlice, float[]> VALUES = new HashMap<>();
    private static final ArrayDeque<float[]> FREE = new ArrayDeque<>();
    private static final Matrix4f SCRATCH = new Matrix4f();

    private Transforms() {
    }

    public static void put(GpuBufferSlice key, DynamicGpuData.Transform value) {
        float[] data = VALUES.computeIfAbsent(key, ignored -> FREE.isEmpty() ? new float[36] : FREE.pop());
        value.modelView().get(SCRATCH).translate(value.modelOffset()).get(data);
        data[16] = value.colorModulator().x();
        data[17] = value.colorModulator().y();
        data[18] = value.colorModulator().z();
        data[19] = value.colorModulator().w();
        value.textureMatrix().get(data, 20);
    }

    public static void relative(Matrix4fc inverse, float[] modelViewWithOffset, float[] output) {
        inverse.mul(SCRATCH.set(modelViewWithOffset), SCRATCH).get(output);
    }

    static float[] read(GpuBufferSlice slice, Matrix4fc rotation, Matrix4fc inverse, float[] output) {
        float[] data = VALUES.get(slice);
        if (data == null || inverse == null) {
            return data;
        }
        // For ordinary staged models the two rotations cancel exactly. Avoid amplifying
        // rounding noise by the distance to the part when only the camera turns.
        if (SCRATCH.set(data).equals(rotation, 0.0F)) {
            SCRATCH.identity().get(output);
        } else {
            relative(inverse, data, output);
        }
        System.arraycopy(data, 16, output, 16, 20);
        return output;
    }

    public static void clear() {
        FREE.addAll(VALUES.values());
        VALUES.clear();
    }
}
