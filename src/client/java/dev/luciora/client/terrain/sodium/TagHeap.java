package dev.luciora.client.terrain.sodium;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.function.Supplier;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.blaze3d.vertex.TlsfAllocator;
import com.mojang.blaze3d.vertex.TlsfAllocator.Allocation;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import dev.luciora.client.SceneResources;
import dev.luciora.diagnostics.SceneTelemetry;

/** One render-thread pool per region manager. Vertex arena relocations do not move these allocations. */
public final class TagHeap implements AutoCloseable {
    static final int PAGE_BYTES = pageBytes();

    private static int pageBytes() {
        int size = Integer.getInteger("luciora.world.pageMiB", Boolean.getBoolean("luciora.world.managed") ? 128 : 32);
        if (size != 32 && size != 64 && size != 128) {
            throw new IllegalArgumentException("Invalid terrain page size");
        }
        return size << 20;
    }

    public interface Mesh extends SceneTelemetry.TaggedMesh {
        float[] luciora$bounds();
        void luciora$attach(long[] tags, float[] bounds);
    }

    public interface Storage extends SceneTelemetry.TaggedStorage {
        Slots luciora$slots();
        int luciora$indices(int section);
    }

    private static final class Page extends TlsfAllocator.Heap {
        final TlsfAllocator allocator;
        final GpuBuffer buffer;
        final int number;
        long resourceId;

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
        private final long[] constantTag0 = new long[256];
        private final long[] constantTag1 = new long[256];
        private final int[][] ranges = new int[256][];
        private final float[][] bounds = new float[256][];

        public void remove(int section) {
            Allocation allocation = allocations[section];
            if (allocation != null) {
                ((Page) allocation.getHeap()).allocator.free(allocation);
                allocations[section] = null;
            }
            counts[section] = 0;
            constantTag0[section] = 0;
            constantTag1[section] = 0;
            bounds[section] = null;
        }

        public void vertices(int section, int[] segments) {
            int[] buckets = ranges[section];
            if (buckets == null) {
                ranges[section] = buckets = new int[14];
            } else {
                Arrays.fill(buckets, 0);
            }
            int cursor = 0;
            for (int i = 0; i < 14; i += 2) {
                int count = segments[i] / 4;
                if (count != 0) {
                    int slot = CompactTags.bucket(segments[i + 1]) * 2;
                    buckets[slot] = cursor;
                    buckets[slot + 1] = count;
                    cursor += count;
                }
            }
        }

        int[] ranges(int section) {
            return ranges[section];
        }

        int faces(int section) {
            return counts[section];
        }

        long constantTag0(int section) {
            return constantTag0[section];
        }

        long constantTag1(int section) {
            return constantTag1[section];
        }

        long resourceId(int section) {
            if (allocations[section] == null) {
                return 0;
            }
            Page page = (Page) allocations[section].getHeap();
            if (page.resourceId == 0) {
                page.resourceId = SceneResources.id(page.buffer);
            }
            return page.resourceId;
        }

        public GpuBuffer buffer(int section) {
            return allocations[section] == null ? null : ((Page) allocations[section].getHeap()).buffer;
        }

        public long offset(int section, int faces) {
            if (faces != counts[section]) {
                throw new IllegalStateException("Resident terrain tag count mismatch");
            }
            return allocations[section] == null ? 0 : allocations[section].getOffsetFromHeap();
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
    private Arena stagingArena;
    private MemorySegment stagingData;

    private MemorySegment staging(long capacity) {
        if (stagingData == null || stagingData.byteSize() < capacity) {
            if (stagingArena != null) {
                stagingArena.close();
            }
            stagingArena = Arena.ofConfined();
            stagingData = stagingArena.allocate(Math.max(64L << 10, Long.highestOneBit(capacity - 1) * 2), CompactTags.STRIDE);
        }
        return stagingData;
    }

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
            if (slots.counts[section] != 0) {
                throw new IllegalStateException("Previous tags still resident");
            }
            long[] tags = mesh.luciora$faceTags();
            boolean constant = CompactTags.constant(tags);
            Allocation allocation = constant ? null : allocate(tags.length * (long) Long.BYTES);
            slots.allocations[section] = allocation;
            slots.counts[section] = tags.length / 2;
            slots.bounds[section] = mesh.luciora$bounds();
            if (constant) {
                slots.constantTag0[section] = tags[0];
                slots.constantTag1[section] = tags[1];
                mesh.luciora$attach(null, null);
                return;
            }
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
            if (writes.isEmpty()) {
                return;
            }
            writes.sort(Comparator.comparingInt((Write w) -> w.page.number).thenComparingLong(Write::offset));
            try {
                var data = staging(capacity);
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
        if (stagingArena != null) {
            stagingArena.close();
            stagingArena = null;
            stagingData = null;
        }
    }
}
