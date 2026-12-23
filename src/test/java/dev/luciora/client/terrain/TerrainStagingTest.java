package dev.luciora.client.terrain;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.concurrent.Callable;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;

import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.Timeout;

@Timeout(10)
final class TerrainStagingTest {
    @Test
    void copiesOnlyRemainingBytesAndPreservesIndexOnlyUploads() {
        var vertices = ByteBuffer.wrap(new byte[]{9, 1, 2, 3, 8}).position(1).limit(4);
        var indices = ByteBuffer.allocateDirect(4).putInt(42).flip().asReadOnlyBuffer();
        try (var pool = new TerrainStaging(64, 1);
             var batch = pool.stage(vertices, indices);
             var resort = pool.stage(null, indices)) {
            assertEquals(1, vertices.position());
            assertEquals(0, indices.position());
            vertices.put(1, (byte) 7);
            assertEquals(ByteBuffer.wrap(new byte[]{1, 2, 3}), batch.vertices());
            assertEquals(42, batch.indices().getInt(0));
            assertNull(resort.vertices());
            assertEquals(indices, resort.indices());
            assertEquals(0, MemorySegment.ofBuffer(batch.indices()).address() % 16);
            assertEquals(0, MemorySegment.ofBuffer(resort.indices()).address() % 16);
        }
    }

    @Test
    void sealedSlabStaysPinnedUntilItsLastConsumerAndOverflowNeverExpandsPool() {
        try (var pool = new TerrainStaging(32, 1)) {
            var bytes = ByteBuffer.allocate(16).putInt(0, 37);
            long address;
            try (var held = pool.stage(bytes, null)) {
                address = MemorySegment.ofBuffer(held.vertices()).address();
                try (var second = pool.stage(null, bytes)) {
                    assertTrue(second.indices().isDirect());
                }
                bytes.putInt(0, 89);
                try (var extra = pool.stage(bytes, null);
                     var large = pool.stage(ByteBuffer.allocate(33), null)) {
                    assertFalse(extra.vertices().isDirect());
                    assertFalse(large.vertices().isDirect());
                    assertEquals(89, extra.vertices().getInt(0));
                    assertEquals(37, held.vertices().getInt(0));
                }
            }
            try (var next = pool.stage(null, bytes)) {
                assertEquals(address, MemorySegment.ofBuffer(next.indices()).address());
                assertEquals(89, next.indices().getInt(0));
            }
        }
    }

    @Test
    void failedCopiesDoNotLeakPins() {
        ByteBuffer invalid;
        try (var arena = Arena.ofConfined()) {
            invalid = arena.allocate(16).asByteBuffer();
        }
        try (var pool = new TerrainStaging(16, 1)) {
            assertThrows(IllegalStateException.class, () -> {
                try (var unexpected = pool.stage(invalid, null)) {
                    // Release the reservation even if the runtime accepts an invalid source.
                }
            });
            var valid = pool.stage(ByteBuffer.allocate(16), null);
            try (valid) {
                assertTrue(valid.vertices().isDirect());
            }
            assertThrows(IllegalStateException.class, valid::close);
        }
    }

    @Test
    void epochCloseRejectsNewProducersAndWaitsForOutstandingCopies() throws Exception {
        var pool = new TerrainStaging(64, 1);
        var held = pool.stage(ByteBuffer.allocate(16).putInt(0, 51), null);
        var view = held.vertices();
        var closer = Thread.ofPlatform().daemon().start(pool::close);
        try (held) {
            long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(3);
            while (System.nanoTime() < deadline) {
                try (var pending = pool.stage(null, null)) {
                    if (pending == null) {
                        break;
                    }
                }
                Thread.yield();
            }
            try (var pending = pool.stage(null, null)) {
                assertNull(pending);
            }
            assertTrue(closer.isAlive());
            assertEquals(51, view.getInt(0));
        }
        closer.join(3000);
        assertFalse(closer.isAlive());
        assertThrows(IllegalStateException.class, () -> view.getInt(0));
    }

    @Test
    void concurrentWorkersPublishIndependentBytesToOneConsumer() throws Exception {
        try (var pool = new TerrainStaging(1024, 2);
             var workers = Executors.newFixedThreadPool(8)) {
            var jobs = new ArrayList<Callable<TerrainStaging.Slice>>();
            for (int i = 0; i < 256; i++) {
                int id = i;
                jobs.add(() -> pool.stage(ByteBuffer.allocate(16).putInt(0, id), ByteBuffer.allocate(8).putInt(0, ~id)));
            }
            for (int round = 0; round < 4; round++) {
                var results = workers.invokeAll(jobs);
                for (int i = results.size() - 1; i >= 0; i--) {
                    try (var slice = results.get(i).get()) {
                        assertEquals(i, slice.vertices().getInt(0));
                        assertEquals(~i, slice.indices().getInt(0));
                    }
                }
            }
        }
    }
}
