package dev.luciora.client.renderpearl;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.renderpearl.api.pipeline.BlendFunction;
import org.junit.jupiter.api.Test;

final class CanvasPolicyTest {
    @Test
    void translatesClipCoordinatesAndPreservesOriginalProjection() {
        float[] matrices = new float[48];
        matrices[11] = -1;
        matrices[15] = 1;
        matrices[8] = 0.25F;
        var shifted = CanvasPolicy.shift(matrices, 0.125F, -0.25F);
        assertEquals(16, shifted.length);
        assertEquals(0.125F, shifted[8]);
        assertEquals(0.25F, shifted[9]);
        assertEquals(0.125F, shifted[12]);
        assertEquals(-0.25F, shifted[13]);
        assertEquals(0.25F, matrices[8]);
        assertEquals(0, matrices[9]);
    }

    @Test
    void excludesDestinationDependentNonlinearBlends() {
        assertTrue(CanvasPolicy.blend(null));
        assertTrue(CanvasPolicy.blend(BlendFunction.ADDITIVE));
        assertTrue(CanvasPolicy.blend(BlendFunction.TRANSLUCENT));
        assertFalse(CanvasPolicy.blend(BlendFunction.INVERT));
    }
}
