package dev.luciora.client.renderpearl;

import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import java.lang.foreign.MemorySegment;
import java.util.Arrays;

import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import dev.luciora.client.rhi.NativeBuffer;

/** Keep the general pipeline until canvas selection and all host writes have finished. */
final class ZeroBaseDraws {
    private LucioraPipeline[] pipelines = new LucioraPipeline[0];
    private GpuBufferSlice[] arguments = new GpuBufferSlice[0];
    private long[] offsets = new long[0];
    private int size;

    boolean isEmpty() {
        return size == 0;
    }

    int capacity() {
        return pipelines.length + arguments.length;
    }

    void trim(int maxEntries) {
        if (size != 0) {
            throw new IllegalStateException("Cannot trim pending draws");
        }
        if (offsets.length > maxEntries) {
            pipelines = new LucioraPipeline[maxEntries];
            arguments = new GpuBufferSlice[maxEntries];
            offsets = new long[maxEntries];
        }
    }

    void add(LucioraPipeline pipeline, GpuBufferSlice slice, long offset) {
        if (size == offsets.length) {
            int capacity = Math.max(16, size * 2);
            pipelines = Arrays.copyOf(pipelines, capacity);
            arguments = Arrays.copyOf(arguments, capacity);
            offsets = Arrays.copyOf(offsets, capacity);
        }
        pipelines[size] = pipeline;
        arguments[size] = slice;
        offsets[size++] = offset;
    }

    void discard(long checkpoint) {
        while (size > 0 && offsets[size - 1] >= checkpoint) {
            pipelines[--size] = null;
            arguments[size] = null;
        }
    }

    void apply(MemorySegment commands) {
        for (int i = 0; i < size; i++) {
            long draw = offsets[i];
            var slice = arguments[i];
            if (slice.buffer() instanceof NativeBuffer buffer
                    && buffer.zeroBaseIndexed(slice.offset(), slice.length(), commands.get(JAVA_INT, draw + 20))) {
                long original = commands.get(JAVA_LONG, draw + 8);
                commands.set(JAVA_LONG, draw + 8, pipelines[i].zeroBaseHandle(original));
            }
        }
    }
}
