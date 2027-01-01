package dev.luciora.client.renderpearl;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Objects;

final class LucioraNoopBuffer implements GpuBuffer {
    private final int usage;
    private final long size;
    private ByteBuffer storage;
    private boolean closed;

    LucioraNoopBuffer(int usage, long size) {
        this.usage = usage;
        this.size = size;
    }

    @Override public long size() { return size; }
    @Override public int usage() { return usage; }
    @Override public boolean isClosed() { return closed; }

    @Override
    public GpuBufferSlice.MappedView map(long offset, long length, boolean read, boolean write) {
        if (closed) throw new IllegalStateException("Buffer closed");
        Objects.checkFromIndexSize(offset, length, size);
        if (storage == null) {
            // FIXME: Decouple text measurement from vanilla glyph baking and upload.
            // Even without GUI rendering, layout triggers LWJGL memCopy in BitmapProvider.ImageDataHolder.gpuData().
            // Keep writable mappings direct: passing a heap buffer here crashes the JVM.
            int bytes = Math.toIntExact(size);
            storage = write || (usage & USAGE_MAP_WRITE) != 0 ? ByteBuffer.allocateDirect(bytes) : ByteBuffer.allocate(bytes);
        }
        var data = storage.slice(Math.toIntExact(offset), Math.toIntExact(length)).order(ByteOrder.nativeOrder());
        return new GpuBufferSlice.MappedView(slice(offset, length), data, () -> {});
    }

    @Override public void close() {
        closed = true;
        storage = null;
    }
}
