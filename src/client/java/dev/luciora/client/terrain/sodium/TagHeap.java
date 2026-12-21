package dev.luciora.client.terrain.sodium;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.function.Supplier;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.blaze3d.vertex.TlsfAllocator;
import com.mojang.blaze3d.vertex.TlsfAllocator.Allocation;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import dev.luciora.diagnostics.SceneTelemetry;

/** One render-thread pool per region manager. Vertex arena relocations do not move these allocations. */
public final class TagHeap implements AutoCloseable {
    static final int PAGE_BYTES = 32 << 20;

    public interface Mesh extends SceneTelemetry.TaggedMesh {
        float[] luciora$bounds();
        void luciora$attach(long[] tags, float[] bounds);
    }

    public interface Storage extends SceneTelemetry.TaggedStorage {
        Slots luciora$slots();
        int luciora$indices(int section);
    }

    public interface Region {
        long[] luciora$fadeStarts();
    }

    private static final class Page extends TlsfAllocator.Heap {
        final TlsfAllocator allocator;
        final GpuBuffer buffer;
        final int number;

        Page(GpuBuffer buffer, int number) {
            super(buffer.size());
            this.buffer = buffer;
            this.number = number;
            allocator = new TlsfAllocator(this);
        }
    }

    public static final class Slots implements AutoCloseable {
        private final Allocation[] allocations = new Allocation[256];
        private final int[] counts = new int[256];
        private final float[][] bounds = new float[256][];

        public void remove(int section) {
            Allocation allocation = allocations[section];
            if (allocation != null) {
                ((Page) allocation.getHeap()).allocator.free(allocation);
                allocations[section] = null;
                counts[section] = 0;
                bounds[section] = null;
            }
        }

        public GpuBuffer buffer(int section) {
            return ((Page) allocations[section].getHeap()).buffer;
        }

        public long offset(int section, int faces) {
            if (faces != counts[section]) {
                throw new IllegalStateException("Resident terrain tag count mismatch");
            }
            return allocations[section].getOffsetFromHeap();
        }

        public float[] bounds(int section) {
            return bounds[section];
        }

        @Override
        public void close() {
            for (int i = 0; i < allocations.length; i++) {
                remove(i);
            }
        }
    }

    @FunctionalInterface
    interface Transfer {
        void write(GpuBuffer buffer, long offset, ByteBuffer data);
    }

    private record Write(Page page, long offset, long reserved, Mesh mesh) {
    }

    private final ArrayList<Page> pages = new ArrayList<>();
    private final Supplier<GpuBuffer> createBuffer;
    private int nextPage;

    public TagHeap() {
        this(() -> RenderSystem.getDevice().createBuffer(() -> "Luciora terrain tags",
                GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_UNIFORM_TEXEL_BUFFER, PAGE_BYTES));
    }

    TagHeap(Supplier<GpuBuffer> createBuffer) {
        this.createBuffer = createBuffer;
    }

    Allocation allocate(long bytes) {
        if (bytes <= 0 || bytes > PAGE_BYTES || bytes % CompactTags.STRIDE != 0) {
            throw new IllegalArgumentException("Invalid tag allocation size " + bytes);
        }
        for (var page : pages) {
            var allocation = page.allocator.allocate(bytes, CompactTags.STRIDE);
            if (allocation != null) {
                return allocation;
            }
        }
        var page = new Page(createBuffer.get(), nextPage++);
        pages.add(page);
        var allocation = page.allocator.allocate(bytes, CompactTags.STRIDE);
        if (allocation == null) {
            throw new IllegalStateException("Tag stream exceeds empty page capacity");
        }
        return allocation;
    }

    /** A batch lives only on the upload stack, after Sodium has removed all replaced vertex segments. */
    public final class Batch {
        private final ArrayList<Write> writes = new ArrayList<>();
        private long capacity;

        public void add(Slots slots, int section, Mesh mesh) {
            if (slots.allocations[section] != null) {
                throw new IllegalStateException("Previous tags still resident");
            }
            long[] tags = mesh.luciora$faceTags();
            Allocation allocation = allocate(tags.length * (long) Long.BYTES);
            slots.allocations[section] = allocation;
            slots.counts[section] = tags.length / 2;
            slots.bounds[section] = mesh.luciora$bounds();
            writes.add(new Write((Page) allocation.getHeap(), allocation.getOffsetFromHeap(), allocation.getSize(), mesh));
            capacity += allocation.getSize();
        }

        public void upload() {
            if (!writes.isEmpty()) {
                var encoder = RenderSystem.getDevice().createCommandEncoder();
                upload((buffer, offset, data) -> encoder.writeToBuffer(buffer.slice(offset, data.remaining()), data));
            }
            trim();
        }

        void upload(Transfer transfer) {
            writes.sort(Comparator.comparingInt((Write w) -> w.page.number).thenComparingLong(Write::offset));
            try (var staging = Arena.ofConfined()) {
                var data = staging.allocate(capacity, CompactTags.STRIDE);
                long cursor = 0;
                int i = 0;
                while (i < writes.size()) {
                    var first = writes.get(i);
                    long start = cursor;
                    long end;
                    long used;
                    do {
                        var write = writes.get(i++);
                        var tags = write.mesh.luciora$faceTags();
                        MemorySegment.copy(tags, 0, data, ValueLayout.JAVA_LONG, cursor, tags.length);
                        used = cursor + tags.length * (long) Long.BYTES;
                        // TLSF rounds up to a size class. Only bridge padding owned by this batch.
                        cursor += write.reserved;
                        end = write.offset + write.reserved;
                    } while (i < writes.size() && writes.get(i).page == first.page && writes.get(i).offset == end);
                    transfer.write(first.page.buffer, first.offset, data.asSlice(start, used - start).asByteBuffer());
                }
            } finally {
                for (var write : writes) {
                    write.mesh.luciora$attach(null, null);
                }
                writes.clear();
                capacity = 0;
            }
        }
    }

    public void trim() {
        pages.removeIf(page -> {
            if (!page.allocator.isCompletelyFree()) {
                return false;
            }
            page.buffer.close();
            return true;
        });
    }

    @Override
    public void close() {
        for (var page : pages) {
            page.buffer.close();
        }
        pages.clear();
    }
}
