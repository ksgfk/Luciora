package dev.luciora.client.terrain;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.util.ArrayList;

import org.junit.jupiter.api.Test;

final class WorldGuardTest {
    @Test
    void keepsDrawsProtectedAcrossTerrainUploadAndHand() {
        var guard = new WorldGuard(message -> { });
        Object buffer = new Object();
        guard.begin();
        guard.extracted();
        guard.draw(buffer, 0, 64);
        guard.worldEnded();
        assertTrue(guard.upload());
        guard.draw(buffer, 128, 64);
        guard.write(buffer, 64, 64);
        assertEquals(0, guard.errors());
        guard.write(buffer, 63, 1);
        guard.write(buffer, 128, 1);
        assertFalse(guard.end());
        assertEquals(2, guard.errors());
    }

    @Test
    void disjointWritesAndPostWorldReallocationAreAllowed() {
        var errors = new ArrayList<String>();
        var guard = new WorldGuard(errors::add);
        Object heap = new Object();
        guard.begin();
        guard.reference(heap, 16, 32);
        guard.reference(heap, 64, 64);
        guard.extracted();
        guard.write(heap, 0, 16);
        guard.write(heap, 48, 16);
        guard.write(heap, 128, 1);
        guard.write(new Object(), 16, 32);
        guard.worldEnded();
        guard.write(heap, 24, 8);
        assertTrue(guard.upload());
        assertFalse(guard.upload());
        guard.end();
        assertTrue(errors.isEmpty());
    }

    @Test
    void protectsAnAllocationAsSoonAsItIsReferenced() {
        var errors = new ArrayList<String>();
        var guard = new WorldGuard(errors::add);
        Object heap = new Object();
        guard.begin();
        guard.write(heap, 16, 32);
        guard.reference(heap, 16, 32);
        guard.write(heap, 16, 32);
        guard.extracted();
        guard.worldEnded();
        assertFalse(guard.upload());
        guard.end();
        assertEquals(1, errors.size());
    }

    @Test
    void rejectsPartialOverlapFreeCloseAndEarlyUpload() throws InterruptedException {
        var errors = new ArrayList<String>();
        var guard = new WorldGuard(errors::add);
        Object heap = new Object();
        guard.begin();
        guard.reference(heap, 16, 32);
        guard.extracted();
        guard.write(heap, 47, 100);
        Thread.ofPlatform().start(() -> guard.write(heap, 0, 17)).join();
        guard.released(heap);
        assertFalse(guard.upload());
        assertEquals(4, errors.size());
        guard.worldEnded();
        assertFalse(guard.upload());
        guard.end();
        assertEquals(4, guard.errors());
    }
}
