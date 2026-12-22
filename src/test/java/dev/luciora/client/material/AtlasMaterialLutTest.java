package dev.luciora.client.material;

import static org.junit.jupiter.api.Assertions.assertEquals;

import org.junit.jupiter.api.Test;

final class AtlasMaterialLutTest {
    @Test
    void sharedSpritesPreferDefaultThenFluidRegardlessOfIterationOrder() {
        for (boolean reversed : new boolean[]{true, false}) {
            var choice = new AtlasMaterialLut.Choice();
            choice.add(reversed ? 11 : 2, reversed ? 2 : 1);
            choice.add(reversed ? 2 : 11, reversed ? 1 : 2);
            assertEquals(11, choice.id());
            choice.add(7, 2);
            assertEquals(7, choice.id());
            choice.add(17, 3);
            choice.add(1, 2);
            assertEquals(17, choice.id());
        }
    }

    @Test
    void gridDividesEveryBoundaryAndDegeneratesForSingleTexels() {
        int step = 2048;
        for (int boundary : new int[]{0, 32, 96, 80, 16}) {
            step = AtlasMaterialLut.gcd(step, boundary);
        }
        assertEquals(16, step);
        assertEquals(1, AtlasMaterialLut.gcd(step, 1));
        assertEquals(1, AtlasMaterialLut.gcd(step, 33));
        for (int pixel = 0; pixel < 2048; pixel++) {
            assertEquals(pixel >= 80 && pixel < 96, pixel / step == 5);
        }
    }
}
