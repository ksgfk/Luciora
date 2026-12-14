package dev.luciora.client.pipeline;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotEquals;

import java.nio.ByteBuffer;
import net.minecraft.world.phys.Vec3;
import org.junit.jupiter.api.Test;

class WaterInteractionsTest {
    private static ByteBuffer capture(WaterInteractions waves) {
        var bytes = ByteBuffer.allocate(4 + WaterInteractions.LIMIT * 16);
        waves.write(bytes);
        assertEquals(bytes.capacity(), bytes.position());
        return bytes;
    }

    @Test
    void stoppedSourcesReleasePressureButKeepWorldSpaceRipples() {
        var waves = new WaterInteractions();
        var camera = new Vec3(-29999872.75, 61.5, 29123300.875);
        waves.begin(60, camera);
        int motion = WaterInteractions.motion(-16, 6, 2, 10);
        waves.disturb(7, camera.x + 1.25, 63.75, camera.z - .625, motion, 8);
        var first = capture(waves);
        assertEquals(1, first.getInt(0));
        assertEquals(1.25f, first.getFloat(4));
        assertEquals(2.25f, first.getFloat(8));
        assertEquals(-.625f, first.getFloat(12));
        assertEquals(0xff804081, first.getInt(16));
        waves.begin(60.2, camera.add(4, 0, -1));
        var later = capture(waves);
        assertEquals(1, later.getInt(0));
        assertEquals(-2.75f, later.getFloat(4));
        assertEquals(.375f, later.getFloat(12));
        assertEquals(0, later.getInt(16));
        waves.begin(63.3, camera);
        assertEquals(0, capture(waves).getInt(0));
    }

    @Test
    void sourcesAreUniqueAndAWeakDistantCandidateCannotEvictAnImpact() {
        var waves = new WaterInteractions();
        waves.begin(0, Vec3.ZERO);
        for (int i = 1; i <= WaterInteractions.LIMIT; i++) waves.disturb(i, i, 0, 0, i, 1);
        waves.disturb(1, 0, 0, 0, 42, 8);
        waves.disturb(10, -40, 0, 0, 301, 1);
        var current = capture(waves);
        assertEquals(WaterInteractions.LIMIT, current.getInt(0));
        assertEquals(42, current.getInt(16));
        for (int i = 1; i <= WaterInteractions.LIMIT; ++i) assertNotEquals(301, current.getInt(i * 16));
        waves.disturb(11, -.5, 0, 0, 302, 3);
        assertEquals(302, capture(waves).getInt(WaterInteractions.LIMIT * 16));
    }
}
