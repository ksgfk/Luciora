package dev.luciora.client.terrain;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotEquals;

import dev.luciora.client.renderpearl.WorldFrameData;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import net.minecraft.core.Direction;
import org.junit.jupiter.api.Test;

class TerrainMaterialsTest {
    @Test
    void companionAxesSurviveMixedResolutionAndWideAtlases() {
        var n = new TerrainMaterials.Companion(153, 307, 48, 24);
        var s = new TerrainMaterials.Companion(768, 8250, 32, 512);
        var maps = TerrainMaterials.encodeMaps(16368, 16368, 16, 16, n, s);
        assertEquals(16368 | 16368 << 16, maps.origin());
        assertEquals(153 | 307 << 16, maps.normal());
        assertEquals(768 | 8250 << 16, maps.specular());
        assertEquals(16 | 16 << 16, maps.extent());
        assertEquals(48 | 24 << 16, maps.normalSize());
        assertEquals(32 | 512 << 16, maps.specularSize());
        var wide = TerrainMaterials.encodeMaps(24576, 17056, 64, 16, n, null);
        assertEquals(24576 | 17056 << 16, wide.origin());
        assertEquals(153 | 307 << 16, wide.normal());
        assertEquals(0, wide.specular());
        assertEquals(64 | 16 << 16, wide.extent());
        assertEquals(maps.normalSize(), wide.normalSize());
        assertEquals(0, wide.specularSize());
    }

    @Test
    void partialOrUnselectedShellsCannotHideTheInnerSurface() {
        int[] faces = new int[17];
        var quad = ByteBuffer.allocate(128).order(ByteOrder.LITTLE_ENDIAN);
        for (int width : new int[]{16, 12}) {
            for (int axis = 0; axis < 3; ++axis) {
                for (int sign : new int[]{-1, 1}) {
                    int code = 0;
                    for (int i = 0; i < 4; ++i) {
                        float[] xyz = new float[3];
                        xyz[axis] = .5f + sign * width / 32f;
                        xyz[(axis + 1) % 3] = .5f + ((i & 1) * 2 - 1) * width / 32f;
                        xyz[(axis + 2) % 3] = .5f + ((i & 2) - 1) * width / 32f;
                        for (int c = 0; c < 3; ++c) quad.putFloat(i * 32 + 4 * c, xyz[c]);
                        code = GelShell.corner(code, xyz[0], xyz[1], xyz[2]);
                    }
                    assertEquals(width, code >> 8);
                    faces[width] |= GelShell.side(code);
                }
            }
        }
        int both = (1 << 16) | (1 << 12);
        assertEquals(both, GelShell.closedWidths(faces));
        assertEquals(256, GelShell.material(both, quad, 0));
        faces[16] &= ~2;
        assertEquals(12 << 18, GelShell.material(GelShell.closedWidths(faces), quad, 0));
        assertEquals(0, GelShell.material(0, quad, 0));
        quad.putFloat(0, .5f);
        assertEquals(0, GelShell.material(both, quad, 0));
        assertEquals(0, GelShell.side(GelShell.corner(0, Float.NaN, 0, 0)));
    }

    @Test
    void crystalGrowthIsSignedAndIndependentOfEnumOrder() {
        for (var name : new String[]{"amethyst_cluster", "large_amethyst_bud", "amethyst_block", "budding_amethyst"})
            assertEquals(11, TerrainMaterials.classify(name));
        assertEquals(1, TerrainMaterials.crystalGrowth(Direction.EAST));
        assertEquals(2, TerrainMaterials.crystalGrowth(Direction.WEST));
        assertEquals(3, TerrainMaterials.crystalGrowth(Direction.UP));
        assertEquals(4, TerrainMaterials.crystalGrowth(Direction.DOWN));
        assertEquals(5, TerrainMaterials.crystalGrowth(Direction.SOUTH));
        assertEquals(6, TerrainMaterials.crystalGrowth(Direction.NORTH));
    }

    @Test
    void atlasAndStateFamilies() {
        assertEquals(1, TerrainMaterials.classify("water_flow"));
        assertEquals(2, TerrainMaterials.classify("lava_still"));
        assertEquals(5, TerrainMaterials.classify("waxed_weathered_copper_bulb"));
        assertEquals(7, TerrainMaterials.classify("deepslate_copper_ore"));
        assertEquals(8, TerrainMaterials.classify("polished_blackstone_bricks"));
        assertEquals(14, TerrainMaterials.classify("green_wool"));
        assertEquals(16, TerrainMaterials.classify("pale_oak_leaves"));
        assertNotEquals(17, TerrainMaterials.classify("grass_block_top"));
        assertNotEquals(1, TerrainMaterials.classify("water_cauldron"));
        assertEquals(624, WorldFrameData.BYTES);
    }

    @Test
    void hangingAndRootedStemsShareWeightsAcrossBoundaries() {
        assertEquals(12, TerrainMaterials.anchors(0, false, false));
        assertEquals(3, TerrainMaterials.anchors(0, false, true));
        for (int i = 0; i < 5; i++) {
            assertEquals(TerrainMaterials.anchors(i, true, false) >> 2, TerrainMaterials.anchors(i + 1, false, false) & 3);
            assertEquals(TerrainMaterials.anchors(i, true, true) & 3, TerrainMaterials.anchors(i + 1, false, true) >> 2);
        }
        assertEquals(17, TerrainMaterials.classify("pale_hanging_moss"));
        assertEquals(17, TerrainMaterials.classify("kelp_plant"));
        assertEquals(0, TerrainMaterials.classify("dried_kelp_block"));
        assertEquals(25, TerrainMaterials.classify("glow_lichen"));
    }

    @Test
    void mineralPalettePreservesUniformFallbackAndSeparatesHostRock() {
        int[] bins = new int[256];
        int axis = OrePalette.axis("block/nether_gold_ore");
        int rock = OrePalette.coordinate(0xff723232, axis);
        int ore = OrePalette.coordinate(0xffffca30, axis);
        bins[rock] = 200;
        assertEquals(0, OrePalette.fit(bins, axis));
        bins[ore] = 56;
        assertEquals(0x80000000 | 5 << 16 | ore << 8 | rock, OrePalette.fit(bins, axis));
        assertEquals(0, OrePalette.coordinate(0xff777777, OrePalette.axis("diamond_ore")));
        assertEquals(255, OrePalette.coordinate(0xff000000, OrePalette.axis("coal_ore")));
        assertEquals(255, OrePalette.coordinate(0xff00ffff, OrePalette.axis("diamond_ore")));
    }

    @Test
    void fluidFlowAndFreeSurfaceFlagsDoNotOverlap() {
        int sample = FluidSurface.encode(-1, .25, .75f, FluidSurface.LIFT | FluidSurface.STREAM);
        assertEquals(-127, (byte)sample);
        assertEquals(32, (byte)(sample >> 8));
        assertEquals(191, sample >> 16 & 255);
        assertEquals(17, sample >>> 24);
        assertEquals(true, FluidSurface.mobile(sample));
        for (int anchor : new int[] { FluidSurface.FALL, FluidSurface.CONTAINED, FluidSurface.CAULDRON })
            assertEquals(false, FluidSurface.mobile(sample | anchor));
    }

    @Test
    void waterfallKeepsFlowAndSignedSourceHeightAcrossSections() {
        int flow = FluidSurface.encode(-.75, 1, .9f, FluidSurface.FALL | FluidSurface.STREAM);
        for (int crest = -2032; crest <= 2032; ++crest) {
            int sample = FluidSurface.falling(flow, crest);
            assertEquals(crest, (sample >> 28) * 256 + (sample >> 16 & 255));
            assertEquals(flow & 0x0f00ffff, sample & 0x0f00ffff);
            assertEquals(false, FluidSurface.mobile(sample));
        }
    }

    @Test
    void packedOriginsRoundTripIncludingOffsets() {
        for (int i = 0; i < 16; ++i)
            for (int offset = -7; offset <= 7; ++offset)
                assertEquals(i, TerrainMaterials.coordinate((i * 15 + offset + 7) | 0x1f00));
    }

    @Test
    void flatRaisedAndDrainingCornersShareAWorldOrientation() {
        assertEquals(0x55, SectionClimate.corners(0, 0));
        assertEquals(0x54, SectionClimate.corners(1, 0));
        assertEquals(0x50, SectionClimate.corners(2, 0));
        assertEquals(0x5a, SectionClimate.corners(0, 2));
        assertEquals(0xe9, SectionClimate.corners(0, 0b110_100_000));
        assertEquals(0xff, SectionClimate.corners(0, 0b111_101_111));
        assertEquals(0, SectionClimate.corners(0b111_101_111, 0));
    }

    @Test
    void diagonalCrossHandlesWindingAndDegenerateQuads() {
        var data = ByteBuffer.allocate(128).order(ByteOrder.LITTLE_ENDIAN);
        assertEquals(127 << 8, TerrainMaterials.normal(data, 0));
        data.putFloat(32, 1).putFloat(64, 1).putFloat(68, 1).putFloat(100, 1);
        assertEquals(127 << 16, TerrainMaterials.normal(data, 0));
        data.putFloat(32, 0).putFloat(36, 1).putFloat(96, 1).putFloat(100, 0);
        assertEquals(129 << 16, TerrainMaterials.normal(data, 0));
    }
}
