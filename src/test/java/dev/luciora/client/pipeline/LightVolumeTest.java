package dev.luciora.client.pipeline;

import static java.lang.foreign.ValueLayout.JAVA_INT;
import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

import dev.luciora.bridge.NativeRenderer;
import java.util.Arrays;
import java.util.BitSet;
import net.minecraft.world.phys.shapes.Shapes;
import net.minecraft.core.BlockPos;
import org.junit.jupiter.api.Test;

class LightVolumeTest {
    @Test
    void bubblesUseGridCoordinatesAndStopBeforeReflections() {
        var volume = new LightVolume();
        int header = NativeRenderer.WORLD_VOLUME_BYTES;
        int count = NativeRenderer.WORLD_DETAIL_COUNT_OFFSET;
        int cells = header + NativeRenderer.WATER_SECTION_BYTES;
        volume.beginVolume();
        volume.appendWater(171, new int[NativeRenderer.WATER_SECTION_BYTES / Integer.BYTES], -1);
        var camera = new BlockPos(-17, 63, 15);
        volume.appendBubbles(new int[]{0x123, 0x1fff}, 48, 48, 48, camera);
        volume.appendBubbles(new int[]{0x1ff0}, 16, 48, 48, camera);
        int base = volume.reserveReflection(0);
        volume.finishVolume();
        var snapshot = volume.snapshot();
        assertEquals(2, snapshot.get(JAVA_INT, count + 12));
        assertEquals(4098, snapshot.get(JAVA_INT, count));
        assertEquals(51 | 50 << 7 | 49 << 14, snapshot.get(JAVA_INT, cells));
        assertEquals(63 | 63 << 7 | 63 << 14 | 1 << 21, snapshot.get(JAVA_INT, cells + 4));
        assertEquals(cells + 8, base * Integer.BYTES);
        volume.beginVolume();
        volume.finishVolume();
        assertEquals(0, volume.snapshot().get(JAVA_INT, count + 12));
        assertEquals(header, volume.snapshot().byteSize());
    }

    @Test
    void boxUnionsHaveSparseRanksAndSharedProfiles() {
        var lower = Shapes.box(0, 0, 0, 1, .5, 1);
        var slab = LightGeometry.profile(lower, 0);
        var upper = Shapes.box(0, .5, .5, 1, 1, 1);
        var step = LightGeometry.profile(Shapes.or(lower, upper), 0x80ff40);
        assertArrayEquals(new int[] { 1 << 24, (31 << 15) | (15 << 20) | (31 << 25) }, slab);
        assertEquals(0x0280ff40, step[0]);
        for (int family = 0; family < 4; ++family) {
            var tagged = LightGeometry.profile(Shapes.or(lower, upper), (family << 24) | 0x80ff40);
            assertEquals(family, tagged[1] >>> 30);
            tagged[1] &= 0x3fffffff;
            assertArrayEquals(step, tagged);
        }
        var geometry = new LightGeometry();
        assertNull(geometry.finish());
        geometry.append(0, slab);
        geometry.append(15, step);
        geometry.append(4095, slab);
        int[] data = geometry.finish();
        assertEquals(264, data.length);
        assertEquals((256 << 16) | 0x8001, data[0]);
        assertEquals((258 << 16) | 0x8000, data[255]);
        assertEquals(259, data[256]);
        assertEquals(261, data[257]);
        assertEquals(259, data[258]);
        assertArrayEquals(step, Arrays.copyOfRange(data, data[257], data.length));
        assertNull(geometry.finish());
    }

    @Test
    void sparseDetailOffsetsMoveWithTheWaterBoundary() {
        var volume = new LightVolume();
        int[] water = new int[NativeRenderer.WATER_SECTION_BYTES / Integer.BYTES];
        int[] detail = { 3, 2, 1 };
        int base = NativeRenderer.WORLD_VOLUME_BYTES / Integer.BYTES;
        int directory = NativeRenderer.WORLD_DETAIL_COUNT_OFFSET - 343 * Integer.BYTES;
        volume.beginVolume();
        int old = volume.appendDetail(22, detail, -1);
        volume.finishVolume();
        assertEquals(base, old);
        volume.beginVolume();
        volume.appendWater(12, water, -1);
        int moved = volume.appendDetail(23, detail, old);
        volume.finishVolume();
        assertEquals(base + water.length, moved);
        assertEquals(3, volume.snapshot().get(JAVA_INT, NativeRenderer.WORLD_DETAIL_COUNT_OFFSET));
        assertEquals(0, volume.snapshot().get(JAVA_INT, directory + 22 * Integer.BYTES));
        assertEquals(moved, volume.snapshot().get(JAVA_INT, directory + 23 * Integer.BYTES));
        assertEquals(1, volume.snapshot().getAtIndex(JAVA_INT, moved + 2));
        volume.beginVolume();
        assertEquals(base, volume.appendDetail(22, detail, moved));
        volume.finishVolume();
        assertEquals(3, volume.snapshot().getAtIndex(JAVA_INT, base));
        volume.beginVolume();
        volume.finishVolume();
        assertEquals(0, volume.snapshot().get(JAVA_INT, NativeRenderer.WORLD_DETAIL_COUNT_OFFSET));
        assertEquals(NativeRenderer.WORLD_VOLUME_BYTES, volume.snapshot().byteSize());
    }

    @Test
    void exposedHeightsKeepGapsAndBothVerticalWords() {
        var section = new int[NativeRenderer.WATER_SECTION_BYTES / Integer.BYTES];
        LightVolume.fillWater(section, 15, 7, 15, 8 / 9f);
        LightVolume.fillWater(section, 15, 8, 15, 1 / 9f);
        LightVolume.fillWater(section, 15, 10, 15, 4 / 9f);
        LightVolume.fillWater(section, 15, 15, 15, 1);
        assertEquals(0x80000000, section[510]);
        assertEquals(0x90000401, section[511]);
        assertTrue(LightVolume.isWater(section, 15, 7, 15));
        assertTrue(LightVolume.isWater(section, 15, 10, 15));
        assertFalse(LightVolume.isWater(section, 15, 9, 15));
        assertFalse(LightVolume.isWater(section, 15, 15, 14));
        assertFalse(LightVolume.isWater(null, 0, 0, 0));
    }

    @Test
    void exposedWaterPacksTopAndClimateWithoutTouchingOptics() {
        var water = new int[NativeRenderer.WATER_SECTION_BYTES / Integer.BYTES];
        water[575] = 0x22446688;
        LightVolume.expose(water, 0, 0, true);
        LightVolume.expose(water, 1, 0, false);
        LightVolume.expose(water, 2, 15, true);
        LightVolume.expose(water, 3, 15, false);
        LightVolume.expose(water, 255, 12, true);
        assertEquals(0x22446688, water[575]);
        assertEquals(0x10300121, water[576]);
        assertEquals(0, water[577]);
        assertEquals(0x2d000000, water[639]);
    }

    @Test
    void denseWaterSlotsFollowMovingSectionsAndDiscardDrainedRecords() {
        int header = NativeRenderer.WORLD_VOLUME_BYTES;
        int bytes = NativeRenderer.WATER_SECTION_BYTES;
        int lookup = header - (343 + 1) * Integer.BYTES;
        var volume = new LightVolume();
        var a = new int[bytes / Integer.BYTES];
        var b = new int[bytes / Integer.BYTES];
        var c = new int[bytes / Integer.BYTES];
        a[0] = 8;
        b[0] = 4;
        c[c.length - 1] = 0x12345678;
        volume.beginVolume();
        volume.appendWater(0, a, -1);
        int slotB = volume.appendWater(15, b, -1);
        int slotC = volume.appendWater(342, c, -1);
        volume.finishVolume();
        var first = volume.snapshot();
        assertTrue(first.isReadOnly());
        assertEquals(header + 3 * bytes, first.byteSize());
        assertEquals(3, first.get(JAVA_INT, header - Integer.BYTES));
        assertEquals(3, first.get(JAVA_INT, lookup + 342 * Integer.BYTES));
        assertEquals(8, first.get(JAVA_INT, header));
        assertEquals(4, first.get(JAVA_INT, header + bytes));
        assertEquals(0x12345678, first.get(JAVA_INT, first.byteSize() - Integer.BYTES));

        volume.beginVolume();
        slotB = volume.appendWater(14, b, slotB);
        slotC = volume.appendWater(341, c, slotC);
        volume.finishVolume();
        var moved = volume.snapshot();
        assertEquals(header + 2 * bytes, moved.byteSize());
        assertEquals(0, moved.get(JAVA_INT, lookup));
        assertEquals(0, moved.get(JAVA_INT, lookup + 342 * Integer.BYTES));
        assertEquals(1, moved.get(JAVA_INT, lookup + 14 * Integer.BYTES));
        assertEquals(2, moved.get(JAVA_INT, lookup + 341 * Integer.BYTES));
        assertEquals(4, moved.get(JAVA_INT, header));
        assertEquals(0x12345678, moved.get(JAVA_INT, moved.byteSize() - Integer.BYTES));

        volume.beginVolume();
        volume.appendWater(13, b, slotB);
        volume.appendWater(340, c, slotC);
        volume.finishVolume();
        assertEquals(1, volume.snapshot().get(JAVA_INT, lookup + 13 * Integer.BYTES));
        assertEquals(0, volume.snapshot().get(JAVA_INT, lookup + 14 * Integer.BYTES));
        assertEquals(4, volume.snapshot().get(JAVA_INT, header));

        volume.beginVolume();
        volume.finishVolume();
        assertEquals(header, volume.snapshot().byteSize());
        assertEquals(0, volume.snapshot().get(JAVA_INT, header - Integer.BYTES));
        assertEquals(0, volume.snapshot().get(JAVA_INT, lookup + 13 * Integer.BYTES));

        volume.beginVolume();
        volume.appendWater(13, a, -1);
        volume.finishVolume();
        assertEquals(header + bytes, volume.snapshot().byteSize());
        assertEquals(8, volume.snapshot().get(JAVA_INT, header));
    }

    @Test
    void underwaterRadianceSamplesFollowTheSparseStreamAndDisappearAfterSurfacing() {
        var volume = new LightVolume();
        int count = NativeRenderer.WORLD_DETAIL_COUNT_OFFSET;
        int header = NativeRenderer.WORLD_VOLUME_BYTES;
        volume.beginVolume();
        volume.appendDetail(6, new int[] { 1, 2, 3 }, -1);
        int first = volume.reserveReflection(0);
        assertEquals(header / Integer.BYTES + 3, first);
        assertEquals(first + 4096, volume.reserveReflection(26));
        volume.finishVolume();
        var wet = volume.snapshot();
        assertEquals(header + (8192 + 3) * Integer.BYTES, wet.byteSize());
        assertEquals(8192 + 3, wet.get(JAVA_INT, count));
        assertEquals(1 | 1 << 26, wet.get(JAVA_INT, count + 4));
        assertEquals(first, wet.get(JAVA_INT, count + 8));
        assertEquals(0x1fe, LightVolume.sampleLight(14, 15, true));
        assertEquals(0x7b, LightVolume.sampleLight(11, 7, false));
        volume.beginVolume();
        volume.finishVolume();
        assertEquals(header, volume.snapshot().byteSize());
        assertEquals(0, volume.snapshot().get(JAVA_INT, count + 4));
        assertEquals(0, volume.snapshot().get(JAVA_INT, count + 8));
    }

    @Test
    void mixedWaterUsesOnlyWetCellsAndRebasesPalettesAfterCompaction() {
        var encoder = new WaterOptics();
        int words = NativeRenderer.WATER_SECTION_BYTES / Integer.BYTES;
        int[] water = new int[words];
        int[] values = new int[64];
        for (int i = 0; i < 64; ++i) values[i] = 0x10101010 + i;
        encoder.encode(water, 1, values, Long.MIN_VALUE);
        assertEquals(values[63], water[WaterOptics.COLORS + 1]);
        assertNull(encoder.finish());

        encoder.encode(water, 63, values, -1L);
        for (int i = 0; i < 64; ++i) values[i] = i & 3;
        encoder.encode(water, 62, values, -1L);
        encoder.encode(water, 61, values, 1L | Long.MIN_VALUE);
        int[] tiles = encoder.finish();
        assertEquals(64 + 8 + 4, tiles.length);
        assertEquals(0x1010104f, tiles[63]);
        assertEquals(0xe4e4e4e4, tiles[71]);
        assertEquals(3, tiles[73]);
        assertEquals(0x80000000, tiles[75]);
        assertEquals(0xe4000000, water[WaterOptics.MODES + 3]);

        var volume = new LightVolume();
        int offset = -1;
        int header = NativeRenderer.WORLD_VOLUME_BYTES / Integer.BYTES;
        for (int prefix : new int[] {0, 3, 3, 0}) {
            volume.beginVolume();
            int slot = volume.appendWater(342, water, offset < 0 ? -1 : 1);
            if (prefix != 0) volume.appendDetail(0, new int[prefix], -1);
            offset = volume.appendOptics(slot, water, tiles, offset);
            volume.finishVolume();
            assertEquals(header + words + prefix, offset);
            for (int tile = 61; tile < 64; ++tile) {
                int color = WaterOptics.COLORS + tile;
                assertEquals(offset + water[color], volume.snapshot().getAtIndex(JAVA_INT, header + color));
            }
            assertEquals(0x80000000, volume.snapshot().getAtIndex(JAVA_INT, offset + 75));
        }
    }

    @Test
    void sectionRingIsBijectiveAroundNegativeAndBorderCoordinates() {
        assertEquals(266988, NativeRenderer.WORLD_VOLUME_BYTES);
        assertEquals(265596, NativeRenderer.WORLD_DETAIL_COUNT_OFFSET);
        assertEquals(2576, NativeRenderer.WATER_SECTION_BYTES);
        assertEquals(NativeRenderer.WORLD_VOLUME_BYTES, new LightVolume().snapshot().byteSize());
        assertEquals(NativeRenderer.WORLD_VOLUME_BYTES, Integer.BYTES * (LightVolume.address(6, 6, 6)
            + LightVolume.WORDS + WaterInteractions.LIMIT * (WaterInteractions.BLOCKS + 1) + 2 * (343 + 1) + 3));
        assertEquals(192 * 171, LightVolume.address(3, 3, 3));
        assertEquals(192 * 172, LightVolume.address(4, 3, 3));
        assertEquals(192 * 164, LightVolume.address(3, 3, 2));
        for (int center : new int[] { -1875000, -1, 0, 1874999 }) {
            var occupied = new BitSet();
            for (int x = 0; x < 7; ++x) {
                for (int y = 0; y < 7; ++y) {
                    for (int z = 0; z < 7; ++z) {
                        int at = LightVolume.slot(center + x - 3, y - 4, center + z - 3);
                        assertFalse(occupied.get(at));
                        occupied.set(at);
                    }
                }
            }
            assertEquals(343, occupied.cardinality());
            assertEquals(343, occupied.length());
        }
    }

    @Test
    void surfaceParticlesCanRiseFromTheSectionBelowButNotFallFromAbove() {
        assertTrue(LightVolume.supportsMotes(0, -54, 0));
        assertFalse(LightVolume.supportsMotes(0, -55, 0));
        assertTrue(LightVolume.supportsMotes(0, 27, 0));
        assertFalse(LightVolume.supportsMotes(0, 28, 0));
        assertFalse(LightVolume.supportsMotes(23, -47, 23));
        assertTrue(LightVolume.supportsMotes(1, -12, 27));
    }

    @Test
    void darkParticleBoundsIncludeTheBiomeFilterAcrossSectionEdges() {
        assertTrue(LightVolume.reachesMotes(27, 0, 0));
        assertTrue(LightVolume.reachesMotes(0, -42, 0));
        assertTrue(LightVolume.reachesMotes(14, 14, -29));
        assertFalse(LightVolume.reachesMotes(28, 0, 0));
        assertFalse(LightVolume.reachesMotes(0, 0, -43));
        assertFalse(LightVolume.reachesMotes(17, -32, 17));
    }
}
