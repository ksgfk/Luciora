package dev.luciora.client.terrain.sodium;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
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
    private RenderRegion region;
    private RegionSections state;
    private GpuBuffer vertices;
    private GpuBuffer index;
    private long vertexId;
    private long indexId;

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
            if (it == null || !it.hasNext()) {
                continue;
            }
            region = list.getRegion();
            state = ((RegionSections.Region) region).luciora$sections();
            vertices = null;
            index = null;
            do {
                section(writer, it.nextByteAsInt());
            } while (it.hasNext());
        }
        vertices = null;
        index = null;
        region = null;
        state = null;
    }

    private void section(SceneFrameWriter writer, int section) {
        boolean dirty = state.changed(section);
        if (dirty || SceneResources.VERIFY) {
            if (!layers(writer, section, dirty)) {
                return;
            }
        } else {
            buffers(state.indexed[section]);
        }
        long frame = writer.frame();
        SceneResources.seen(vertices, frame, false);
        if (state.indexed[section]) {
            SceneResources.seen(index, frame, false);
        }
        for (int i = section * 3; i < section * 3 + 3; i++) {
            var page = state.tags[i];
            if (page != null) {
                SceneResources.seen(page, frame, true);
            }
        }
        writer.visibleSection(state.sectionIds[section], state.faces[section]);
    }

    private void buffers(boolean indexed) {
        if (vertices == null) {
            vertices = region.getResources().getGeometryBuffer();
            vertexId = SceneResources.id(vertices);
        }
        if (indexed && index == null) {
            index = region.getResources().getIndexBuffer();
            indexId = SceneResources.id(index);
        }
    }

    private boolean layers(SceneFrameWriter writer, int section, boolean dirty) {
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
            if (!started && dirty) {
                upsert(writer, section, slots);
            }
            started = true;
            int indices = pass.isTranslucent() && SectionRenderDataUnsafe.isLocalIndex(pointer) ? resident.luciora$indices(section) : 0;
            buffers(indices != 0);
            layer(writer, section, slots, pointer, indices, DefaultTerrainRenderPasses.getPassIndex(pass), dirty);
        }
        return started;
    }

    private void upsert(SceneFrameWriter writer, int section, TagHeap.Slots slots) {
        writer.upsertSection(state.prepare(section), region.getOriginX() + LocalSectionIndex.unpackX(section) * 16,
                region.getOriginY() + LocalSectionIndex.unpackY(section) * 16,
                region.getOriginZ() + LocalSectionIndex.unpackZ(section) * 16, state.fadeStarts[section], slots.bounds(section));
    }

    private void layer(SceneFrameWriter writer, int section, TagHeap.Slots slots, long pointer, int indices, int kind, boolean dirty) {
        int faces = slots.faces(section);
        long offset = SectionRenderDataUnsafe.getBaseVertex(pointer) * 20;
        long indexOffset = indices == 0 ? 0 : SectionRenderDataUnsafe.getBaseElement(pointer) * 4;
        var tags = slots.buffer(section);
        long tagOffset = slots.offset(section, faces);
        if (SceneResources.VERIFY) {
            SceneResources.GUARD.reference(vertices, offset, faces * 80L);
            if (indices != 0) {
                SceneResources.GUARD.reference(index, indexOffset, indices * 4L);
            }
            if (tags != null) {
                SceneResources.GUARD.reference(tags, tagOffset, faces * (long) CompactTags.STRIDE, true);
            }
        }
        if (dirty) {
            state.faces[section] += faces;
            state.indexed[section] |= indices != 0;
            state.tags[section * 3 + kind] = tags;
            writer.compactLayer(kind, vertexId, offset, indices == 0 ? 0 : indexId, indexOffset, faces,
                    indices == 0 ? faces * 6 : indices, slots.ranges(section), slots.resourceId(section), tagOffset,
                    slots.constantTag0(section), slots.constantTag1(section));
        }
    }
}
