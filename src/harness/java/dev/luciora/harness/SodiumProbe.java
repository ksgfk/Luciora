package dev.luciora.harness;

import dev.luciora.harness.mixin.SodiumRendererAccessor;
import dev.luciora.harness.mixin.SodiumStorageAccessor;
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
        var manager = ((SodiumRendererAccessor) SodiumWorldRenderer.instance()).lucioraHarness$manager();
        var lists = manager.getRenderLists().iterator(true);
        while (lists.hasNext()) {
            var list = lists.next();
            var region = list.getRegion();
            var resources = region.getResources();
            var sections = list.sectionsWithGeometryIterator(true);
            while (sections != null && sections.hasNext()) {
                int section = sections.nextByteAsInt();
                boolean visible = false;
                for (var pass : DefaultTerrainRenderPasses.ALL) {
                    var storage = region.getStorage(pass);
                    if (storage == null) {
                        continue;
                    }
                    long pointer = storage.getDataPointer(section);
                    int faces = quads(pointer);
                    if (faces > 0) {
                        visible = true;
                        boolean indexed = SectionRenderDataUnsafe.isLocalIndex(pointer)
                                || ((SodiumStorageAccessor) storage).lucioraHarness$shared()[section] > 0;
                        // Each live region/pass storage owns exactly one independent tag heap.
                        ProbeStats.layer(resources.getGeometryBuffer(), storage, indexed ? resources.getIndexBuffer() : null,
                                faces, pass == DefaultTerrainRenderPasses.SOLID, pass == DefaultTerrainRenderPasses.TRANSLUCENT);
                    }
                }
                if (visible) {
                    ProbeStats.section();
                }
            }
        }
    }

    static int quads(long pointer) {
        int count = 0;
        for (int i = 0; i < 7; i++) {
            count += Math.toIntExact(SectionRenderDataUnsafe.getVertexCount(pointer, i));
        }
        return count / 4;
    }
}
