package dev.luciora.client.terrain;

import com.mojang.blaze3d.vertex.StagingBuffer;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.CommandEncoder;
import java.nio.ByteBuffer;

/** Carries upload sizes for the Minecraft address allocator while native owns the vertex and index bytes. */
public final class NoopTerrainStagingBuffer extends StagingBuffer {
    private BufferHandle last;

    @Override
    public BufferHandle tryAppend(ByteBuffer buffer) {
        int size = buffer.remaining();
        if (last == null || last.size() != size) {
            last = new BufferHandle(0, size) {
                @Override
                public void close() {}
            };
        }
        return last;
    }

    @Override
    protected ByteBuffer getWriteBuffer() {
        throw new UnsupportedOperationException("Retained terrain staging buffer is disabled");
    }

    @Override
    protected void copyTo(CommandEncoder encoder, GpuBuffer dstBuffer, long dstOffset, long stagingBufferOffset, long copySize) {}

    @Override
    public void close() {}
}
