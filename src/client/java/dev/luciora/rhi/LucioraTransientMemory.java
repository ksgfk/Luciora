package dev.luciora.rhi;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.buffers.TransientMemory;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.List;

final class LucioraTransientMemory implements TransientMemory {
    @Override public ByteBuffer allocateCpu(long size, long alignment, long minimum, long element) {
        return ByteBuffer.allocateDirect(Math.toIntExact(size)).order(ByteOrder.nativeOrder());
    }

    @Override public GpuBufferSlice allocateGpu(long size, long alignment, int usage, long minimum, long element) {
        return new LucioraGpuBuffer(usage, size).slice();
    }

    @Override public GpuBufferSlice.MappedView allocateGpuMapped(long size, long alignment, int usage, long minimum, long element) {
        return allocateGpu(size, alignment, usage, minimum, element).map(false, true);
    }

    @Override public GpuBufferSlice.MappedView allocateStaging(long size, long alignment, int usage, long minimum, long element) {
        return new LucioraGpuBuffer(usage, size).map(false, true);
    }

    @Override public GpuBufferSlice uploadGpu(List<ByteBuffer> data, long alignment, int usage, long minimum, long element) {
        if ((usage & (GpuBuffer.USAGE_MAP_WRITE | GpuBuffer.USAGE_COPY_SRC)) != 0) return uploadStaging(data, alignment, usage, minimum, element);
        return new LucioraGpuBuffer(usage, totalSize(data, alignment)).slice();
    }

    private static long totalSize(List<ByteBuffer> data, long alignment) {
        long size = 0;
        for (var buffer : data) size = Math.addExact(size, aligned(buffer.remaining(), alignment));
        return size;
    }

    @Override public GpuBufferSlice uploadStaging(List<ByteBuffer> data, long alignment, int usage, long minimum, long element) {
        var target = new LucioraGpuBuffer(usage, totalSize(data, alignment));
        long offset = 0;
        for (var buffer : data) {
            target.bytes(offset, buffer.remaining()).put(buffer.duplicate());
            offset += aligned(buffer.remaining(), alignment);
        }
        return target.slice();
    }

    private static long aligned(long length, long alignment) {
        if (alignment < 1) throw new IllegalArgumentException("Invalid alignment");
        return Math.addExact(length, (alignment - length % alignment) % alignment);
    }

    @Override public List<GpuBufferSlice> multiUploadGpu(List<ByteBuffer> data, long alignment, int usage) {
        if ((usage & (GpuBuffer.USAGE_MAP_WRITE | GpuBuffer.USAGE_COPY_SRC)) != 0) return multiUploadStaging(data, alignment, usage);
        return data.stream().map(buffer -> new LucioraGpuBuffer(usage, buffer.remaining()).slice()).toList();
    }

    @Override public List<GpuBufferSlice> multiUploadStaging(List<ByteBuffer> data, long alignment, int usage) {
        return data.stream().map(buffer -> {
            var target = new LucioraGpuBuffer(usage, buffer.remaining());
            target.bytes(0, buffer.remaining()).put(buffer.duplicate());
            return target.slice();
        }).toList();
    }
}
