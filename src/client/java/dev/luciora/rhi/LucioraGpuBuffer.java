package dev.luciora.rhi;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Objects;

final class LucioraGpuBuffer implements GpuBuffer {
    private static final int DRAW_USAGE = USAGE_VERTEX | USAGE_INDEX | USAGE_UNIFORM | USAGE_UNIFORM_TEXEL_BUFFER | USAGE_INDIRECT_PARAMETERS;
    private final int usage;
    private final long size;
    private ByteBuffer storage;
    private boolean closed;

    LucioraGpuBuffer(int usage, long size) {
        this.usage = usage;
        this.size = size;
    }

    @Override public long size() { return size; }
    @Override public int usage() { return usage; }
    @Override public boolean isClosed() { return closed; }

    @Override
    public GpuBufferSlice.MappedView map(long offset, long length, boolean read, boolean write) {
        var data = storage(offset, length, write);
        return new GpuBufferSlice.MappedView(slice(offset, length), data, () -> {});
    }

    // Unmapped section heaps use COPY_SRC for relocation and can be much larger than a Java buffer.
    boolean staging() {
        return storage != null || (usage & USAGE_MAP_WRITE) != 0 || ((usage & USAGE_COPY_SRC) != 0 && (usage & DRAW_USAGE) == 0);
    }

    ByteBuffer bytes(long offset, long length) { return storage(offset, length, true); }

    private ByteBuffer storage(long offset, long length, boolean direct) {
        if (closed) throw new IllegalStateException("Buffer closed");
        Objects.checkFromIndexSize(offset, length, size);
        if (storage == null) {
            // BitmapProvider and writable geometry mappings use LWJGL memCopy and require native addresses.
            int bytes = Math.toIntExact(size);
            storage = direct || staging()
                    ? ByteBuffer.allocateDirect(bytes) : ByteBuffer.allocate(bytes);
        } else if (direct && !storage.isDirect()) {
            // A read-only stub may have been mapped before a native writer requested this range.
            storage = ByteBuffer.allocateDirect(storage.capacity()).order(ByteOrder.nativeOrder()).put(storage.duplicate()).flip();
        }
        return storage.slice(Math.toIntExact(offset), Math.toIntExact(length)).order(ByteOrder.nativeOrder());
    }

    @Override public void close() {
        closed = true;
        storage = null;
    }
}
