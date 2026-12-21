package dev.luciora.client.terrain;

import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.bridge.SceneFrameWriter.TerrainUploadPhase;
import dev.luciora.client.SceneResources;
import dev.luciora.client.mixin.terrain.RenderSectionAccessor;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;

public final class VanillaTerrainAdapter implements TerrainSource {
    private static final ChunkSectionLayer[] LAYERS = ChunkSectionLayer.values();

    @Override
    public TerrainUploadPhase uploadPhase() {
        return TerrainUploadPhase.POST_WORLD;
    }

    @Override
    public int capacity(LevelRenderer renderer) {
        return renderer.visibleSections().size();
    }

    /** Called under the dispatcher lock before either vanilla draw path. */
    @Override
    public void extract(LevelRenderer renderer, SceneFrameWriter writer) {
        var visible = renderer.visibleSections();
        for (int i = 0; i < visible.size(); i++) {
            var section = visible.get(i);
            var mesh = section.getSectionMesh();
            if (!(mesh instanceof SectionGeometry.Carrier carrier) || carrier.luciora$geometry() == null) {
                continue;
            }
            SectionGeometry geometry = carrier.luciora$geometry();
            boolean started = false;
            for (var layer : LAYERS) {
                var resident = geometry.resident(layer);
                if (resident == null) {
                    continue;
                }
                var info = resident.layer();
                var slice = resident.slice();
                if (!started) {
                    var origin = section.getRenderOrigin();
                    writer.section(origin.getX(), origin.getY(), origin.getZ(),
                            ((RenderSectionAccessor) section).luciora$uploadedTime(), geometry.bounds());
                    started = true;
                }
                if (resident.indexId() != 0) {
                    SceneResources.GUARD.reference(slice.indexBuffer(), slice.indexBufferOffset(), resident.indexBytes());
                }
                SceneResources.GUARD.reference(slice.vertexBuffer(), slice.vertexBufferOffset(), info.bytes());
                writer.layer(layer.ordinal(), resident.vertexId(), slice.vertexBufferOffset(), info.bytes(),
                        resident.indexId(), slice.indexBufferOffset(), resident.indexBytes(), info.faces(), resident.indices(), info.ranges());
            }
        }
    }
}
