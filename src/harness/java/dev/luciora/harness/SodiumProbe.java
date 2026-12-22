package dev.luciora.harness;

import dev.luciora.harness.mixin.SodiumRendererAccessor;
import net.caffeinemc.mods.sodium.client.render.SodiumWorldRenderer;
import net.caffeinemc.mods.sodium.client.render.chunk.LocalSectionIndex;
import net.caffeinemc.mods.sodium.client.render.chunk.data.SectionRenderDataUnsafe;
import net.caffeinemc.mods.sodium.client.render.chunk.terrain.DefaultTerrainRenderPasses;

public final class SodiumProbe {
    private SodiumProbe() {
    }

    static int solidQuads() {
        var manager = ((SodiumRendererAccessor) SodiumWorldRenderer.instance()).lucioraHarness$manager();
        if (manager == null || !manager.getBuilder().isBuildQueueEmpty() || manager.getBuilder().getBusyThreadCount() != 0) {
            return 0;
        }
        var region = manager.regions.getForChunk(0, 8, 0);
        var storage = region == null ? null : region.getStorage(DefaultTerrainRenderPasses.SOLID);
        return storage == null ? 0 : quads(storage.getDataPointer(LocalSectionIndex.pack(0, 8, 0)));
    }

    public static void inspect() {
        ProbeStats.begin();
    }

    static int quads(long pointer) {
        int count = 0;
        for (int i = 0; i < 7; i++) {
            count += Math.toIntExact(SectionRenderDataUnsafe.getVertexCount(pointer, i));
        }
        return count / 4;
    }
}
