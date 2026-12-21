package dev.luciora.client.terrain.sodium;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.util.Arrays;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import dev.luciora.diagnostics.SceneTelemetry;

/** One arena per region pass. Independent offsets survive Sodium's vertex arena relocations. */
public final class TagArena implements AutoCloseable {
    public interface Mesh extends SceneTelemetry.TaggedMesh {
        float[] luciora$bounds();
        void luciora$attach(long[] tags, float[] bounds);
    }

    public interface Storage {
        TagArena luciora$arena();
        int luciora$indices(int section, boolean local);
    }

    public interface Region {
        long[] luciora$fadeStarts();
    }

    private final long[][] tags = new long[256][];
    private final float[][] bounds = new float[256][];
    private final long[] offsets = new long[256];
    private long live;
    private long cursor;
    private GpuBuffer buffer;

    public void remove(int section) {
        if (tags[section] != null) {
            live -= tags[section].length * 8L;
            tags[section] = null;
            bounds[section] = null;
            if (live == 0) {
                close();
            }
        }
    }

    public void upload(int section, Mesh mesh) {
        remove(section);
        tags[section] = mesh.luciora$faceTags();
        bounds[section] = mesh.luciora$bounds();
        long bytes = tags[section].length * 8L;
        live += bytes;
        if (buffer != null && cursor + bytes <= buffer.size()) {
            offsets[section] = cursor;
            write(buffer, cursor, bytes, section);
            cursor += bytes;
            return;
        }
        // Repack live segments in one transfer when the append tail is exhausted.
        long capacity = Math.max(4096, Long.highestOneBit(live) * 2);
        var next = RenderSystem.getDevice().createBuffer(() -> "Luciora terrain tags",
                GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_UNIFORM_TEXEL_BUFFER, capacity);
        try {
            write(next, 0, live, -1);
        } catch (RuntimeException | Error error) {
            next.close();
            throw error;
        }
        if (buffer != null) {
            buffer.close();
        }
        buffer = next;
        cursor = live;
    }

    private void write(GpuBuffer target, long offset, long bytes, int section) {
        try (var staging = Arena.ofConfined()) {
            MemorySegment data = staging.allocate(bytes, 8);
            long at = 0;
            for (int i = section < 0 ? 0 : section; i < (section < 0 ? tags.length : section + 1); i++) {
                if (tags[i] != null) {
                    offsets[i] = offset + at;
                    MemorySegment.copy(tags[i], 0, data, ValueLayout.JAVA_LONG, at, tags[i].length);
                    at += tags[i].length * 8L;
                }
            }
            RenderSystem.getDevice().createCommandEncoder().writeToBuffer(target.slice(offset, bytes), data.asByteBuffer());
        }
    }

    public float[] bounds(int section) {
        return bounds[section];
    }

    public GpuBuffer buffer() {
        return buffer;
    }

    public long offset(int section, int faces) {
        if (tags[section].length != faces) {
            throw new IllegalStateException("Resident terrain tag count mismatch");
        }
        return offsets[section];
    }

    @Override
    public void close() {
        if (buffer != null) {
            buffer.close();
            buffer = null;
        }
        Arrays.fill(tags, null);
        Arrays.fill(bounds, null);
        live = 0;
        cursor = 0;
    }
}
