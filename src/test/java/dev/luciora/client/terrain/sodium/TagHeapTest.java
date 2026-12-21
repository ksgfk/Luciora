package dev.luciora.client.terrain.sodium;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotSame;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.List;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import org.junit.jupiter.api.Test;

final class TagHeapTest {
    private static final class Buffer implements GpuBuffer {
        private final long size;
        private boolean closed;

        Buffer(long size) {
            this.size = size;
        }

        @Override
        public long size() {
            return size;
        }

        @Override
        public int usage() {
            return USAGE_COPY_DST | USAGE_UNIFORM_TEXEL_BUFFER;
        }

        @Override
        public boolean isClosed() {
            return closed;
        }

        @Override
        public GpuBufferSlice.MappedView map(long offset, long length, boolean read, boolean write) {
            throw new AssertionError("Must use command encoder");
        }

        @Override
        public void close() {
            assertFalse(closed);
            closed = true;
        }
    }

    private static final class Mesh implements TagHeap.Mesh {
        private long[] tags;

        Mesh(long value) {
            tags = new long[64];
            tags[0] = value;
            tags[1] = -value;
        }

        @Override
        public long[] luciora$faceTags() {
            return tags;
        }

        @Override
        public float[] luciora$bounds() {
            return new float[6];
        }

        @Override
        public void luciora$attach(long[] values, float[] bounds) {
            tags = values;
        }
    }

    @Test
    void fillsExactPageAndClosesLiveAllocationsWithManager() {
        assertEquals(2_097_152, TagHeap.PAGE_BYTES / CompactTags.STRIDE);
        var heap = new TagHeap(() -> new Buffer(TagHeap.PAGE_BYTES));
        var slots = new TagHeap.Slots();
        var batch = heap.new Batch();
        batch.add(slots, 0, new Mesh(1));
        batch.upload((buffer, offset, data) -> assertEquals(0, offset));
        var first = slots.buffer(0);
        slots.remove(0);
        var full = heap.allocate(TagHeap.PAGE_BYTES);
        assertEquals(0, full.getOffsetFromHeap());
        assertEquals(TagHeap.PAGE_BYTES, full.getSize());
        batch.add(slots, 1, new Mesh(2));
        batch.upload((buffer, offset, data) -> assertEquals(0, offset));
        var second = slots.buffer(1);
        assertNotSame(first, second);
        heap.close();
        assertTrue(first.isClosed());
        assertTrue(second.isClosed());
    }

    @Test
    void mergesWithinPageAndReclaimsAfterLastFree() {
        var slots = new TagHeap.Slots();
        var writes = new ArrayList<Long>();
        try (var heap = new TagHeap(() -> new Buffer(2048))) {
            assertThrows(IllegalArgumentException.class, () -> heap.allocate(8));
            assertThrows(IllegalArgumentException.class, () -> heap.allocate(TagHeap.PAGE_BYTES + 16));
            var batch = heap.new Batch();
            var first = new Mesh(1);
            batch.add(slots, 0, first);
            for (int i = 1; i < 5; i++) {
                batch.add(slots, i, new Mesh(i + 1));
            }
            var a = slots.buffer(0);
            var b = slots.buffer(4);
            assertSame(a, slots.buffer(3));
            assertNotSame(a, b);
            batch.upload((buffer, offset, data) -> {
                assertEquals(0, offset);
                assertEquals(buffer == a ? 2048 : 512, data.remaining());
                data.order(ByteOrder.nativeOrder());
                for (int i = 0; i < data.remaining(); i += 512) {
                    writes.add(data.getLong(i));
                    assertEquals(-data.getLong(i), data.getLong(i + 8));
                }
            });
            assertEquals(List.of(1L, 2L, 3L, 4L, 5L), writes);
            assertNull(first.luciora$faceTags());
            assertThrows(IllegalStateException.class, () -> slots.offset(0, 2));
            slots.remove(4);
            slots.remove(0);
            slots.remove(2);
            heap.trim();
            assertTrue(b.isClosed());
            assertFalse(a.isClosed());
            batch.add(slots, 2, new Mesh(6));
            batch.add(slots, 0, new Mesh(7));
            writes.clear();
            batch.upload((buffer, offset, data) -> {
                assertSame(a, buffer);
                assertEquals(512, data.remaining());
                writes.add(offset);
            });
            assertEquals(List.of(0L, 1024L), writes);
            slots.close();
            heap.trim();
            assertTrue(a.isClosed());
        }
    }
}
