package dev.luciora.client.world;

import java.util.Arrays;

import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import net.minecraft.client.renderer.DynamicGpuData;
import org.joml.Matrix4f;
import org.joml.Matrix4fc;

/** The ring can grow mid-frame. Both the backing buffer and the byte range are part of the key. */
public final class Transforms {
    private static GpuBufferSlice[] keys = new GpuBufferSlice[128];
    private static int[] indices = new int[128];
    private static float[][] values = new float[64][];
    private static int used;
    private static final Matrix4f SCRATCH = new Matrix4f();

    private Transforms() {
    }

    private static int find(GpuBufferSlice key) {
        int hash = key.hashCode() * 0x9E3779B9;
        int mask = keys.length - 1;
        int slot = (hash ^ hash >>> 16) & mask;
        while (keys[slot] != null && !keys[slot].equals(key)) {
            slot = (slot + 1) & mask;
        }
        return slot;
    }

    public static void put(GpuBufferSlice key, DynamicGpuData.Transform value) {
        if (used == values.length) {
            var oldKeys = keys;
            var oldIndices = indices;
            keys = new GpuBufferSlice[keys.length * 2];
            indices = new int[keys.length];
            values = Arrays.copyOf(values, used * 2);
            for (int i = 0; i < oldKeys.length; i++) {
                if (oldKeys[i] != null) {
                    int slot = find(oldKeys[i]);
                    keys[slot] = oldKeys[i];
                    indices[slot] = oldIndices[i];
                }
            }
        }
        int slot = find(key);
        if (keys[slot] == null) {
            keys[slot] = key;
            indices[slot] = used++;
        }
        int index = indices[slot];
        if (values[index] == null) {
            values[index] = new float[36];
        }
        float[] data = values[index];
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
        int slot = find(slice);
        float[] data = keys[slot] == null ? null : values[indices[slot]];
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
        Arrays.fill(keys, null);
        used = 0;
    }
}
