package dev.luciora.client.terrain;

import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.bridge.SceneFrameWriter.TerrainUploadPhase;
import dev.luciora.client.SceneResources;
import dev.luciora.client.mixin.terrain.RenderSectionAccessor;

import java.util.List;

import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSection;

public final class VanillaTerrainAdapter implements TerrainSource {
    private static final ChunkSectionLayer[] LAYERS = ChunkSectionLayer.values();

    @Override
    public TerrainUploadPhase uploadPhase() {
        return TerrainUploadPhase.POST_WORLD;
    }

    @Override
    public int capacity(LevelRenderer renderer) {
        var scene = GpuWorldScene.current();
        return scene == null ? renderer.visibleSections().size() : scene.capacity();
    }

    /**
     * Called under the dispatcher lock before either vanilla draw path.
     */
    @Override
    public void extract(LevelRenderer renderer, SceneFrameWriter writer) {
        var scene = GpuWorldScene.current();
        if (scene == null) {
            extract(renderer.visibleSections(), writer);
        } else {
            scene.extract(renderer.visibleSections(), writer);
        }
    }

    static void extract(List<RenderSection> visible, SceneFrameWriter writer) {
        for (int i = 0; i < visible.size(); i++) {
            var section = visible.get(i);
            var mesh = section.getSectionMesh();
            if (!(mesh instanceof SectionGeometry.Carrier carrier) || carrier.luciora$geometry() == null) {
                continue;
            }
            SectionGeometry geometry = carrier.luciora$geometry();
            long fade = ((RenderSectionAccessor) section).luciora$uploadedTime();
            int id = geometry.cleanId(fade);
            boolean dirty = id == 0;
            if (dirty) {
                id = geometry.synchronize(fade);
                if (id == 0) {
                    continue;
                }
                var origin = section.getRenderOrigin();
                writer.upsertSection(id, origin.getX(), origin.getY(), origin.getZ(), fade, geometry.bounds());
            }
            geometry.seen(writer.frame());
            if (dirty) {
                writeLayers(writer, geometry);
            }
            if (SceneResources.VERIFY) {
                referenceLayers(geometry);
            }
            writer.visibleSection(id, geometry.drawableFaces());
        }
    }

    static void writeLayers(SceneFrameWriter writer, SectionGeometry geometry) {
        for (var layer : LAYERS) {
            var resident = geometry.resident(layer);
            if (resident == null) {
                continue;
            }
            var info = resident.layer();
            var slice = resident.slice();
            writer.layer(layer.ordinal(), resident.vertexId(), slice.vertexBufferOffset(), info.bytes(), resident.indexId(), slice.indexBufferOffset(), resident.indexBytes(), info.faces(), resident.indices(), info.ranges(), info.format());
        }
    }

    static void referenceLayers(SectionGeometry geometry) {
        for (var layer : LAYERS) {
            var resident = geometry.resident(layer);
            if (resident == null) {
                continue;
            }
            var slice = resident.slice();
            if (resident.indexId() != 0) {
                SceneResources.GUARD.reference(slice.indexBuffer(), slice.indexBufferOffset(), resident.indexBytes());
            }
            SceneResources.GUARD.reference(slice.vertexBuffer(), slice.vertexBufferOffset(), resident.layer().bytes());
        }
    }
}
