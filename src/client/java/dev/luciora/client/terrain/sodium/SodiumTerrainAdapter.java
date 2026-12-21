package dev.luciora.client.terrain.sodium;

import java.util.Arrays;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import dev.luciora.bridge.DrawWriter.Slice;
import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.bridge.SceneFrameWriter.TerrainUploadPhase;
import dev.luciora.client.SceneResources;
import dev.luciora.client.mixin.terrain.SodiumRendererAccessor;
import dev.luciora.client.terrain.TerrainSource;
import net.caffeinemc.mods.sodium.client.render.SodiumWorldRenderer;
import net.caffeinemc.mods.sodium.client.render.chunk.LocalSectionIndex;
import net.caffeinemc.mods.sodium.client.render.chunk.RenderSectionManager;
import net.caffeinemc.mods.sodium.client.render.chunk.data.SectionRenderDataUnsafe;
import net.caffeinemc.mods.sodium.client.render.chunk.region.RenderRegion;
import net.caffeinemc.mods.sodium.client.render.chunk.terrain.DefaultTerrainRenderPasses;
import net.minecraft.client.renderer.LevelRenderer;

public final class SodiumTerrainAdapter implements TerrainSource {
    private final int[] ranges = new int[14];

    private static RenderSectionManager manager() {
        return ((SodiumRendererAccessor) SodiumWorldRenderer.instance()).luciora$manager();
    }

    @Override
    public TerrainUploadPhase uploadPhase() {
        return TerrainUploadPhase.PRE_WORLD;
    }

    @Override
    public int capacity(LevelRenderer renderer) {
        return manager().getVisibleChunkCount();
    }

    @Override
    public void extract(LevelRenderer renderer, SceneFrameWriter writer) {
        var lists = manager().getRenderLists().iterator(false);
        while (lists.hasNext()) {
            var list = lists.next();
            var it = list.sectionsWithGeometryIterator(false);
            while (it != null && it.hasNext()) {
                section(writer, list.getRegion(), it.nextByteAsInt());
            }
        }
    }

    private void section(SceneFrameWriter writer, RenderRegion region, int section) {
        boolean started = false;
        for (var pass : DefaultTerrainRenderPasses.ALL) {
            var storage = region.getStorage(pass);
            if (storage == null) {
                continue;
            }
            long pointer = storage.getDataPointer(section);
            if (SectionRenderDataUnsafe.getSliceMask(pointer) == 0) {
                continue;
            }
            var resident = (TagHeap.Storage) storage;
            var slots = resident.luciora$slots();
            if (!started) {
                writer.section(region.getOriginX() + LocalSectionIndex.unpackX(section) * 16,
                        region.getOriginY() + LocalSectionIndex.unpackY(section) * 16,
                        region.getOriginZ() + LocalSectionIndex.unpackZ(section) * 16,
                        ((TagHeap.Region) region).luciora$fadeStarts()[section], slots.bounds(section));
                started = true;
            }
            int faces = buckets(pointer);
            var resources = region.getResources();
            var vertices = reference(resources.getGeometryBuffer(), SectionRenderDataUnsafe.getBaseVertex(pointer) * 20, faces * 80L, false);
            var tags = reference(slots.buffer(section), slots.offset(section, faces), faces * (long) CompactTags.STRIDE, true);
            int indices = pass.isTranslucent() && SectionRenderDataUnsafe.isLocalIndex(pointer) ? resident.luciora$indices(section) : 0;
            var index = indices == 0 ? Slice.EMPTY
                    : reference(resources.getIndexBuffer(), SectionRenderDataUnsafe.getBaseElement(pointer) * 4, indices * 4L, false);
            writer.compactLayer(DefaultTerrainRenderPasses.getPassIndex(pass), vertices, index, tags,
                    faces, indices == 0 ? faces * 6 : indices, ranges);
        }
    }

    private int buckets(long pointer) {
        Arrays.fill(ranges, 0);
        long facings = SectionRenderDataUnsafe.getFacingList(pointer);
        int faces = 0;
        for (int slot = 0; slot < 7; slot++) {
            int vertices = Math.toIntExact(SectionRenderDataUnsafe.getVertexCount(pointer, slot));
            if (vertices != 0) {
                int bucket = CompactTags.bucket((int) (facings >>> (slot * 8)) & 255);
                ranges[2 * bucket] = faces;
                ranges[2 * bucket + 1] = vertices / 4;
                faces += vertices / 4;
            }
        }
        return faces;
    }

    private static Slice reference(GpuBuffer buffer, long offset, long size, boolean tags) {
        SceneResources.GUARD.reference(buffer, offset, size, tags);
        return new Slice(SceneResources.id(buffer), offset, size);
    }
}
