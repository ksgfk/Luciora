package dev.luciora.client.terrain;

import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.bridge.SceneFrameWriter.TerrainUploadPhase;
import net.minecraft.client.renderer.LevelRenderer;

/**
 * Geometry and visibility stay with their owner. RenderPearl records the original batches.
 */
public final class ExternalRhiProvider implements TerrainSource {
    @Override
    public TerrainUploadPhase uploadPhase() {
        return TerrainUploadPhase.PRE_WORLD;
    }

    @Override
    public int capacity(LevelRenderer renderer) {
        return 0;
    }

    @Override
    public void extract(LevelRenderer renderer, SceneFrameWriter writer) {
    }
}
