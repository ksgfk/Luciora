package dev.luciora.client.renderpearl;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import dev.luciora.bridge.NativeSceneSink;
import dev.luciora.client.rhi.NativeBuffer;
import dev.luciora.client.rhi.NativeRenderer;
import dev.luciora.diagnostics.SurfaceMaterial;

import java.lang.foreign.Arena;
import java.util.List;

/**
 * Immutable device allocation. Tapes retain each version and the native buffer pool retires it by fence.
 */
final class GpuMaterialTable implements AutoCloseable {
    static final int STRIDE = 64;
    private NativeBuffer buffer;

    void replace(NativeRenderer renderer, List<SurfaceMaterial> entries) {
        if (entries.isEmpty() || entries.size() > 65535) {
            throw new IllegalArgumentException("Invalid material table length");
        }
        try (var arena = Arena.ofConfined()) {
            var data = arena.allocate((long) entries.size() * STRIDE, 16);
            for (int i = 0; i < entries.size(); i++) {
                NativeSceneSink.writeMaterial(data, (long) i * STRIDE, entries.get(i));
            }
            var next = renderer.createBuffer(GpuBuffer.USAGE_UNIFORM_TEXEL_BUFFER, data.byteSize(), data.asByteBuffer(), null);
            var old = buffer;
            buffer = next;
            if (old != null) {
                old.close();
            }
        }
    }

    NativeBuffer get(NativeRenderer renderer) {
        if (buffer == null) {
            replace(renderer, List.of(SurfaceMaterial.DEFAULT));
        }
        return buffer;
    }

    @Override
    public void close() {
        if (buffer != null) {
            buffer.close();
            buffer = null;
        }
    }
}
