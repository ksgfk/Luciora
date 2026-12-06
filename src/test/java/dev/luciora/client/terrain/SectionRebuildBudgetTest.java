package dev.luciora.client.terrain;

import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertTrue;

import net.minecraft.core.BlockPos;
import net.minecraft.core.SectionPos;
import org.junit.jupiter.api.Test;

class SectionRebuildBudgetTest {
    @Test
    void deferredWorkCanRunOnTheNextFrameAndEditsAlwaysPass() {
        long far = SectionPos.asLong(-1850000, 0, 1850000);
        assertFalse(SectionRebuildBudget.allows(64, false, far, BlockPos.ZERO));
        assertTrue(SectionRebuildBudget.allows(0, false, far, BlockPos.ZERO));
        assertTrue(SectionRebuildBudget.allows(128, true, far, BlockPos.ZERO));
    }

    @Test
    void nearbyExceptionMatchesTheVanillaStrictDistanceInNegativeSections() {
        long node = SectionPos.asLong(-2, -1, -3);
        BlockPos center = SectionPos.of(node).center();
        assertTrue(SectionRebuildBudget.allows(64, false, node, center.offset(15, 16, 16)));
        assertFalse(SectionRebuildBudget.allows(64, false, node, center.offset(16, 16, 16)));
    }
}
