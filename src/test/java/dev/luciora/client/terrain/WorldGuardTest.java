package dev.luciora.client.terrain;

import static dev.luciora.bridge.SceneFrameWriter.TerrainUploadPhase.POST_WORLD;
import static dev.luciora.bridge.SceneFrameWriter.TerrainUploadPhase.PRE_WORLD;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.util.ArrayList;

import org.junit.jupiter.api.Test;

final class WorldGuardTest {
    @Test
    void protectsPreWorldGeometryIndicesTagsAndDrawsUntilEnd() {
        var guard = new WorldGuard(message -> { });
        Object geometry = new Object();
        Object indices = new Object();
        Object tags = new Object();
        Object draw = new Object();
        guard.begin(PRE_WORLD);
        assertTrue(guard.upload(PRE_WORLD));
        guard.reference(geometry, 80, 80);
        guard.reference(indices, 0, 24);
        guard.reference(tags, 8, 8);
        guard.extracted();
        guard.draw(draw, 0, 16);
        guard.write(tags, 0, 8);
        guard.write(geometry, 160, 80);
        guard.worldEnded();
        guard.draw(draw, 16, 4);
        assertEquals(0, guard.errors());
        guard.released(indices);
        guard.write(geometry, 80, 4);
        guard.write(tags, 15, 8);
        guard.released(draw);
        assertFalse(guard.end());
        guard.released(tags);
        assertEquals(4, guard.errors());
        guard.begin(PRE_WORLD);
        assertTrue(guard.upload(PRE_WORLD));
        guard.extracted();
        guard.worldEnded();
        assertTrue(guard.end());
    }

    @Test
    void rejectsMissingOrRepeatedPreWorldUploads() {
        var guard = new WorldGuard(message -> { });
        guard.begin(PRE_WORLD);
        assertFalse(guard.upload(POST_WORLD));
        guard.extracted();
        guard.worldEnded();
        assertFalse(guard.end());
        guard.begin(PRE_WORLD);
        assertTrue(guard.upload(PRE_WORLD));
        assertFalse(guard.upload(PRE_WORLD));
        guard.extracted();
        guard.worldEnded();
        assertFalse(guard.end());
    }

    @Test
    void keepsDrawsProtectedAcrossTerrainUploadAndHand() {
        var guard = new WorldGuard(message -> { });
        Object buffer = new Object();
        guard.begin(POST_WORLD);
        guard.extracted();
        guard.draw(buffer, 0, 64);
        guard.worldEnded();
        assertTrue(guard.upload(POST_WORLD));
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
        guard.begin(POST_WORLD);
        guard.reference(heap, 16, 32);
        guard.reference(heap, 64, 64);
        guard.extracted();
        guard.write(heap, 0, 16);
        guard.write(heap, 48, 16);
        guard.write(heap, 128, 1);
        guard.write(new Object(), 16, 32);
        guard.worldEnded();
        guard.write(heap, 24, 8);
        assertTrue(guard.upload(POST_WORLD));
        assertFalse(guard.upload(POST_WORLD));
        guard.end();
        assertTrue(errors.isEmpty());
    }

    @Test
    void protectsAnAllocationAsSoonAsItIsReferenced() {
        var errors = new ArrayList<String>();
        var guard = new WorldGuard(errors::add);
        Object heap = new Object();
        guard.begin(POST_WORLD);
        guard.write(heap, 16, 32);
        guard.reference(heap, 16, 32);
        guard.write(heap, 16, 32);
        guard.extracted();
        guard.worldEnded();
        assertFalse(guard.upload(POST_WORLD));
        guard.end();
        assertEquals(1, errors.size());
    }

    @Test
    void rejectsPartialOverlapFreeCloseAndEarlyUpload() throws InterruptedException {
        var errors = new ArrayList<String>();
        var guard = new WorldGuard(errors::add);
        Object heap = new Object();
        guard.begin(POST_WORLD);
        guard.reference(heap, 16, 32);
        guard.extracted();
        guard.write(heap, 47, 100);
        Thread.ofPlatform().start(() -> guard.write(heap, 0, 17)).join();
        guard.released(heap);
        assertFalse(guard.upload(POST_WORLD));
        assertEquals(4, errors.size());
        guard.worldEnded();
        assertFalse(guard.upload(POST_WORLD));
        guard.end();
        assertEquals(4, guard.errors());
    }
}
