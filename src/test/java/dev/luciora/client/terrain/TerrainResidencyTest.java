package dev.luciora.client.terrain;

import static org.junit.jupiter.api.Assertions.assertEquals;

import dev.luciora.bridge.SceneFrameWriter;
import org.junit.jupiter.api.Test;

final class TerrainResidencyTest {
    @Test
    void drainsWorkerReleasesAndIgnoresStaleEpochs() throws InterruptedException {
        var pool = new TerrainResidency();
        var atlas = new SceneFrameWriter.Atlases(1, 0, 0, 1, 1, 1);
        try (var writer = new SceneFrameWriter()) {
            pool.begin(writer, 1, 1, atlas, 2);
            long old = pool.epoch();
            int id = pool.acquire();
            Thread.ofPlatform().start(() -> pool.release(old, id)).join();
            pool.begin(writer, 2, 1, atlas, 2);
            assertEquals(id, pool.acquire());
            pool.reset();
            assertEquals(id, pool.acquire());
            pool.release(old, id);
            pool.begin(writer, 3, 1, atlas, 2);
            assertEquals(2, pool.acquire());
        }
    }
}
