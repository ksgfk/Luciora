package dev.luciora.client.terrain;

import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.bridge.SceneFrameWriter.TerrainUploadPhase;
import dev.luciora.client.terrain.sodium.SodiumTerrainAdapter;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.renderer.LevelRenderer;

/** Both calls see the same prepared draw lists on the render thread. */
public interface TerrainSource {
    static TerrainSource current() {
        return FabricLoader.getInstance().isModLoaded("sodium") ? new SodiumTerrainAdapter() : new VanillaTerrainAdapter();
    }

    TerrainUploadPhase uploadPhase();

    int capacity(LevelRenderer renderer);

    void extract(LevelRenderer renderer, SceneFrameWriter writer);
}
