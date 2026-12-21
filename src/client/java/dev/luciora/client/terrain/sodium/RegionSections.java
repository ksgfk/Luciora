package dev.luciora.client.terrain.sodium;

import java.util.Arrays;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import dev.luciora.client.terrain.TerrainResidency;
import net.caffeinemc.mods.sodium.client.render.chunk.data.SectionRenderDataUnsafe;
import net.caffeinemc.mods.sodium.client.render.chunk.region.RenderRegion;
import net.caffeinemc.mods.sodium.client.render.chunk.terrain.DefaultTerrainRenderPasses;

/** Per-region state shared by the three pass storages and the arena relocation callbacks. */
public final class RegionSections {
    public interface Region {
        RegionSections luciora$sections();
    }

    public interface Storage {
        void luciora$owner(RegionSections sections);
    }

    private final RenderRegion region;
    private final long[] dirtyMask = new long[4];
    private final long[] sectionEpochs = new long[256];
    final int[] sectionIds = new int[256];
    final int[] faces = new int[256];
    final long[] fadeStarts = new long[256];
    final boolean[] indexed = new boolean[256];
    final GpuBuffer[] tags = new GpuBuffer[256 * 3];

    public RegionSections(RenderRegion region) {
        this.region = region;
    }

    public void fade(int section, long start) {
        if (fadeStarts[section] != start) {
            fadeStarts[section] = start;
            dirty(section);
        }
    }

    public void dirty(int section) {
        dirtyMask[section >>> 6] |= 1L << section;
    }

    public void dirtyAll() {
        Arrays.fill(dirtyMask, -1L);
    }

    boolean changed(int section) {
        return sectionEpochs[section] != TerrainResidency.WORLD.epoch() || sectionIds[section] == 0
                || (dirtyMask[section >>> 6] & 1L << section) != 0;
    }

    int prepare(int section) {
        var pool = TerrainResidency.WORLD;
        if (sectionEpochs[section] != pool.epoch() || sectionIds[section] == 0) {
            sectionIds[section] = pool.acquire();
            sectionEpochs[section] = pool.epoch();
        }
        dirtyMask[section >>> 6] &= ~(1L << section);
        faces[section] = 0;
        indexed[section] = false;
        clearTags(section);
        return sectionIds[section];
    }

    private void clearTags(int section) {
        Arrays.fill(tags, section * 3, section * 3 + 3, null);
    }

    public void removed(int section) {
        dirty(section);
        clearTags(section);
        if (sectionIds[section] == 0) {
            return;
        }
        for (var pass : DefaultTerrainRenderPasses.ALL) {
            var storage = region.getStorage(pass);
            if (storage != null && SectionRenderDataUnsafe.getSliceMask(storage.getDataPointer(section)) != 0) {
                return;
            }
        }
        release(section);
    }

    public void release(int section) {
        TerrainResidency.WORLD.release(sectionEpochs[section], sectionIds[section]);
        sectionIds[section] = 0;
        clearTags(section);
    }
}
