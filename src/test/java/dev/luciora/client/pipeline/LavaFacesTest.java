package dev.luciora.client.pipeline;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.util.ArrayList;
import java.util.List;
import org.junit.jupiter.api.Test;

class LavaFacesTest {
    private final LavaFaces lava = new LavaFaces();
    private final List<BlockEmitters.Source> lights = new ArrayList<>();

    @Test
    void orientationsUseTheExposedPlaneAndPartialFluidHeight() {
        for (int i = 0; i < 6; i++) lava.put(i, 15, 8, 4, i == 3 ? 9 : 6);
        lava.flush(lights);
        assertEquals(6, lights.size());
        float mid = 8 + 1f / 3;
        check(0, 0, 16, mid, 4.5f, 2f / 3);
        check(1, 1, 15, mid, 4.5f, 2f / 3);
        check(2, 2, 15.5f, 8 + 2f / 3, 4.5f, 1);
        check(3, 3, 15.5f, 8, 4.5f, 1);
        check(4, 4, 15.5f, mid, 5, 2f / 3);
        check(5, 5, 15.5f, mid, 4, 2f / 3);
    }

    @Test
    void separatedPoolsAndDifferentLevelsNeverShareACentroid() {
        for (int i = 0; i < 4; i++) {
            lava.put(2, 4, 15, 12 + i, 8);
            lava.put(2, 6, 15, 12 + i, 8);
            lava.put(2, 7, 15, 12 + i, 7);
        }
        lava.flush(lights);
        assertEquals(3, lights.size());
        check(0, 2, 4.5f, 15 + 8f / 9, 14, 4);
        check(1, 2, 6.5f, 15 + 8f / 9, 14, 4);
        check(2, 2, 7.5f, 15 + 7f / 9, 14, 4);
        lights.clear();
        lava.flush(lights);
        assertTrue(lights.isEmpty());
        lava.put(2, 5, 15, 12, 8);
        lava.flush(lights);
        assertEquals(1, lights.size());
        check(0, 2, 5.5f, 15 + 8f / 9, 12.5f, 1);
    }

    @Test
    void waterfallRowsDoNotFillAirGaps() {
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++) lava.put(5, 12 + i, 4 + j, 11, j > 1 ? 3 : 9);
        lava.flush(lights);
        assertEquals(3, lights.size());
        check(0, 5, 14, 5, 11, 8);
        check(1, 5, 14, 6 + 1f / 6, 11, 4f / 3);
        check(2, 5, 14, 7 + 1f / 6, 11, 4f / 3);
    }

    @Test
    void fullSectionPreservesTotalRadiantPower() {
        for (int x = 0; x < 16; x++)
            for (int z = 0; z < 16; z++) lava.put(2, x, 0, z, 8);
        lava.flush(lights);
        assertEquals(16, lights.size());
        for (var source : lights) assertEquals(60, source.level());
    }

    private void check(int index, int face, float x, float y, float z, float area) {
        var s = lights.get(index);
        assertEquals(x, s.x(), .00001f);
        assertEquals(y, s.y(), .00001f);
        assertEquals(z, s.z(), .00001f);
        assertEquals(area, s.level() * s.level() / 225, .00001f);
        assertEquals(BlockEmitters.MOLTEN, s.tint());
        assertEquals(BlockEmitters.LAVA | BlockEmitters.THERMAL | (face + 1) << 7, s.flags());
    }
}
