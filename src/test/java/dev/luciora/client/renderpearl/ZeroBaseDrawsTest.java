package dev.luciora.client.renderpearl;

import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import org.junit.jupiter.api.Test;

final class ZeroBaseDrawsTest {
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
