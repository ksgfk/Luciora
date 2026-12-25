package dev.luciora.client.terrain;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNull;

import com.mojang.blaze3d.vertex.QuadInstance;

import java.lang.foreign.MemorySegment;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

import net.minecraft.core.Direction;
import net.minecraft.world.level.CardinalLighting;
import org.junit.jupiter.api.Test;

final class TerrainMaterialsTest {
    @Test
    void restoresWaterloggedSolidAndConsumesOnlyOneSmoothFace() {
        var header = ByteBuffer.allocateDirect(32).order(ByteOrder.nativeOrder());
        long address = MemorySegment.ofBuffer(header).address();
        header.putInt(8, 0x7f7f7f7f);
        try (var scope = new TerrainMaterials(CardinalLighting.DEFAULT)) {
            scope.block(65534);
            int block = scope.fluid(17);
            scope.face(address, 0, Direction.DOWN, null, 1);
            assertEquals(0x10011, header.getInt(24));
            assertEquals(-1, header.getInt(28));
            scope.block(block);
            QuadInstance quad = new QuadInstance();
            for (int i = 0; i < 4; i++) {
                quad.setBrightness(i, (short) (i * 85));
            }
            TerrainMaterials.smooth(quad);
            quad.scaleBrightness(0.5F);
            scope.face(address, 0, Direction.DOWN, null, 3);
            assertEquals(0x3FFFE, header.getInt(24));
            assertEquals(0xFFAA5500, header.getInt(28));
            assertEquals(0x7f7f7f7f, header.getInt(8));
            TerrainMaterials.flat();
            scope.face(address, 0, Direction.NORTH, null, 0);
            assertEquals(-1, header.getInt(28));
            scope.face(address, 0xCC996633, Direction.NORTH, Direction.UP, 0);
            assertEquals(0xCC996633, header.getInt(28));
        }
        assertNull(TerrainMaterials.current());
        FaceBuckets.initialize(address);
        assertEquals(0, header.getInt(24));
        assertEquals(-1, header.getInt(28));
    }

    @Test
    void removesDirectionalFactorsWithClamping() {
        assertEquals(-1, TerrainMaterials.unshade(0x7F7F7F7F, 0.5F));
        assertEquals(-1, TerrainMaterials.unshade(0x99999999, 0.6F));
        assertEquals(-1, TerrainMaterials.unshade(0xCCCCCCCC, 0.8F));
        assertEquals(0xFFFF8000, TerrainMaterials.unshade(0xFF804000, 0.5F));
        assertEquals(-1, TerrainMaterials.unshade(0, 0));
    }
}
