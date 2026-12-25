package dev.luciora.client.renderpearl;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import dev.luciora.diagnostics.LucioraTelemetry.TapeRecycle;

import java.util.ArrayDeque;

import org.junit.jupiter.api.Test;

final class ZeroBaseDrawsTest {
    @Test
    void peakDrawCountRetainsNativeStreamsAcrossFrames() {
        var pool = new ArrayDeque<CommandTape.Storage>();
        try (var storage = new CommandTape.Storage()) {
            var arguments = new GpuBufferSlice(null, 0, 20);
            var memory = storage.commands.append(1 << 20);
            for (int count : new int[]{1024, 1025, 4097, 1025}) {
                storage.pipelines.add(null);
                for (int i = 0; i < count; i++) {
                    storage.zeroBase.add(null, arguments, 64L * i);
                }
                assertEquals(TapeRecycle.POOLED, storage.recycle(pool));
                assertSame(storage, pool.removeFirst());
                assertTrue(storage.zeroBase.isEmpty());
                assertEquals(2048, storage.zeroBase.capacity());
                assertEquals(0, storage.commands.position());
                assertTrue(memory.scope().isAlive());
                assertEquals(memory.address(), storage.commands.append(1 << 20).address());
            }
        }
    }

    @Test
    void poolLimitsStillCloseRejectedStreams() {
        var pool = new ArrayDeque<CommandTape.Storage>();
        try (var storage = new CommandTape.Storage()) {
            var bytes = storage.uploads.append((16 << 20) + 1);
            assertEquals(TapeRecycle.BYTES, storage.recycle(pool));
            assertFalse(bytes.scope().isAlive());
        }
        try (var storage = new CommandTape.Storage()) {
            storage.pipelines.ensureCapacity(4097);
            assertEquals(TapeRecycle.REFERENCES, storage.recycle(pool));
            assertTrue(pool.isEmpty());
        }
        try (var first = new CommandTape.Storage(); var second = new CommandTape.Storage(); var extra = new CommandTape.Storage()) {
            first.recycle(pool);
            second.recycle(pool);
            assertEquals(TapeRecycle.FULL, extra.recycle(pool));
            assertEquals(CommandTape.MAX_IDLE_ITEMS, pool.size());
        }
    }

    @Test
    void rollbackDropsOnlyTheDiscardedGroupAndPoolResetDropsAllReferences() {
        try (var storage = new CommandTape.Storage()) {
            var draws = storage.zeroBase;
            var arguments = new GpuBufferSlice(null, 0, 20);
            draws.add(null, arguments, 32);
            for (int i = 0; i < 32; i++) {
                draws.add(null, arguments, 128 + 64L * i);
            }
            draws.discard(128);
            assertFalse(draws.isEmpty());
            draws.discard(32);
            assertTrue(draws.isEmpty());
            draws.add(null, arguments, 32);
            storage.reset();
            assertTrue(draws.isEmpty());
        }
    }
}
