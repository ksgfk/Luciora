package dev.luciora.client.renderpearl;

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
        return new LucioraNoopBuffer(usage, size).slice();
    }

    @Override public GpuBufferSlice.MappedView allocateGpuMapped(long size, long alignment, int usage, long minimum, long element) {
        return allocateGpu(size, alignment, usage, minimum, element).map(false, true);
    }

    @Override public GpuBufferSlice.MappedView allocateStaging(long size, long alignment, int usage, long minimum, long element) {
        return allocateGpuMapped(size, alignment, usage, minimum, element);
    }

    @Override public GpuBufferSlice uploadGpu(List<ByteBuffer> data, long alignment, int usage, long minimum, long element) {
        long size = 0;
        for (var buffer : data) size += buffer.remaining();
        return allocateGpu(size, alignment, usage, minimum, element);
    }

    @Override public GpuBufferSlice uploadStaging(List<ByteBuffer> data, long alignment, int usage, long minimum, long element) {
        return uploadGpu(data, alignment, usage, minimum, element);
    }

    @Override public List<GpuBufferSlice> multiUploadGpu(List<ByteBuffer> data, long alignment, int usage) {
        return data.stream().map(buffer -> allocateGpu(buffer.remaining(), alignment, usage)).toList();
    }

    @Override public List<GpuBufferSlice> multiUploadStaging(List<ByteBuffer> data, long alignment, int usage) {
        return multiUploadGpu(data, alignment, usage);
    }
}
