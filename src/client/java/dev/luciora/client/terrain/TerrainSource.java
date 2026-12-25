package dev.luciora.client.terrain;

import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.bridge.SceneFrameWriter.TerrainUploadPhase;
import net.minecraft.client.renderer.LevelRenderer;

/**
 * Both calls see the same prepared draw lists on the render thread.
 */
public interface TerrainSource {
    static TerrainSource current() {
        return TerrainGate.external() ? new ExternalRhiProvider() : new VanillaTerrainAdapter();
    }

    TerrainUploadPhase uploadPhase();

    int capacity(LevelRenderer renderer);

    void extract(LevelRenderer renderer, SceneFrameWriter writer);
}
