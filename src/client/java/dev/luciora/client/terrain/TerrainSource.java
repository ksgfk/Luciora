package dev.luciora.client.terrain;

import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.bridge.SceneFrameWriter.TerrainUploadPhase;
import net.minecraft.client.renderer.LevelRenderer;

/**
 * Both calls see the same prepared draw lists on the render thread.
 */
public interface TerrainSource {
    static TerrainSource current() {
        return TerrainGate.external() ? UnavailableTerrainSource.INSTANCE : UnavailableTerrainSource.VANILLA;
    }

    default boolean available() {
        return true;
    }

    TerrainUploadPhase uploadPhase();

    int capacity(LevelRenderer renderer);

    void extract(LevelRenderer renderer, SceneFrameWriter writer);

    /**
     * Renderer-independent fallback when vanilla terrain ASM admission fails before terrain mixins apply.
     */
    final class UnavailableTerrainSource implements TerrainSource {
        private static final TerrainSource VANILLA = new VanillaTerrainAdapter();
        private static final TerrainSource INSTANCE = new UnavailableTerrainSource();

        private UnavailableTerrainSource() {
        }

        @Override
        public boolean available() {
            return false;
        }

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
}
