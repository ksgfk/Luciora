package dev.luciora.client.terrain;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.lang.reflect.Field;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Set;

import net.minecraft.core.SectionPos;
import org.junit.jupiter.api.Test;

final class SectionTicketTest {
    @Test
    void capturesImmutableOriginAndDistinguishesSlotAndCompileGenerations() {
        Object slot = new Object();
        long nodeA = SectionPos.asLong(-90, 10, -22);
        long nodeB = SectionPos.asLong(-25, 10, -22);

        SectionTicket first = SectionTicket.of(slot, nodeA, 1L, 1L);
        SectionTicket recompile = SectionTicket.of(slot, nodeA, 1L, 2L);
        SectionTicket reusedB = SectionTicket.of(slot, nodeB, 2L, 3L);
        SectionTicket reusedBackToA = SectionTicket.of(slot, nodeA, 3L, 4L);

        assertEquals(-1440, first.originX());
        assertEquals(160, first.originY());
        assertEquals(-352, first.originZ());
        assertEquals(-400, reusedB.originX());

        // Same coordinate recompile increments compileGeneration.
        assertEquals(first.sectionNode(), recompile.sectionNode());
        assertEquals(first.slotGeneration(), recompile.slotGeneration());
        assertNotEquals(first.compileGeneration(), recompile.compileGeneration());

        // A -> B -> A slot reuse has distinct slotGeneration even when coordinates match again.
        assertEquals(first.sectionNode(), reusedBackToA.sectionNode());
        assertNotEquals(first.slotGeneration(), reusedBackToA.slotGeneration());
    }

    @Test
    void vetoDisablesWholeLayerTakeoverAndPreservesFallbackFaceOrder() throws Exception {
        Field vetoField = TerrainGate.class.getDeclaredField("veto");
        Field externalField = TerrainGate.class.getDeclaredField("external");
        Field evidenceField = TerrainGate.class.getDeclaredField("EVIDENCE");
        vetoField.setAccessible(true);
        externalField.setAccessible(true);
        evidenceField.setAccessible(true);

        boolean prevVeto = vetoField.getBoolean(null);
        boolean prevExternal = externalField.getBoolean(null);
        @SuppressWarnings("unchecked")
        Set<String> evidence = (Set<String>) evidenceField.get(null);
        Set<String> prevEvidence = Set.copyOf(evidence);
        try {
            vetoField.setBoolean(null, false);
            externalField.setBoolean(null, false);
            evidence.clear();
            assertTrue(TerrainGate.allowWholeLayerTakeover());

            TerrainGate.veto("unit-test-veto");
            assertFalse(TerrainGate.allowElision());
            assertFalse(TerrainGate.allowWholeLayerTakeover());
            assertFalse(TerrainGate.external());

            // Verify FaceBuckets.analyze(..., false, ...) keeps vanilla face-header bytes untouched (P2-01).
            var data = ByteBuffer.allocateDirect(2 * 32 + 2 * 128).order(ByteOrder.nativeOrder());
            data.putInt(0, 0x070707);
            data.putInt(20, 0);
            data.putInt(32, 0x070707);
            data.putInt(52, 1);
            // Quad 0: sloped (OTHER); Quad 1: +X axial (bucket 0). With solid=false, quad 0 must stay at index 0.
            int dict = 64;
            for (int c = 0; c < 4; c++) {
                data.putFloat(dict + c * 32, c / 4.0F);
                data.putFloat(dict + c * 32 + 4, c >= 2 ? 1.0F : 0.0F);
                data.putFloat(dict + c * 32 + 8, (c == 1 || c == 2) ? 1.0F : 0.0F);
                int q1 = dict + 128 + c * 32;
                data.putFloat(q1, 0.0F);
                data.putFloat(q1 + 4, (c == 1 || c == 2) ? 1.0F : 0.0F);
                data.putFloat(q1 + 8, c >= 2 ? 1.0F : 0.0F);
            }
            byte[] before = new byte[data.remaining()];
            data.get(0, before);
            int[] ranges = FaceBuckets.analyze(data, 2, false, FaceBuckets.emptyBounds());
            assertEquals(-1, data.mismatch(ByteBuffer.wrap(before)));
            assertEquals(0, data.getInt(20));
            assertEquals(1, data.getInt(52));
            assertEquals(0, ranges[12]);
            assertEquals(2, ranges[13]);
        } finally {
            vetoField.setBoolean(null, prevVeto);
            externalField.setBoolean(null, prevExternal);
            evidence.clear();
            evidence.addAll(prevEvidence);
        }
    }
}
