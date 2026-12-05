package dev.raynium.client.terrain;

import net.minecraft.core.BlockPos;
import net.minecraft.core.SectionPos;

public final class SectionRebuildBudget {
    static final int ORDINARY_LIMIT = 64;

    private SectionRebuildBudget() {}

    /** Always admit player edits and the same nearby sections that LevelRenderer can rebuild synchronously. */
    public static boolean allows(int scheduled, boolean playerChanged, long node, BlockPos camera) {
        if (scheduled < ORDINARY_LIMIT || playerChanged)
            return true;
        int dx = SectionPos.sectionToBlockCoord(SectionPos.x(node), 8) - camera.getX();
        int dy = SectionPos.sectionToBlockCoord(SectionPos.y(node), 8) - camera.getY();
        int dz = SectionPos.sectionToBlockCoord(SectionPos.z(node), 8) - camera.getZ();
        return (long)dx * dx + (long)dy * dy + (long)dz * dz < 768;
    }
}
