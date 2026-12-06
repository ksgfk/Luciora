package dev.luciora.client.world;

import dev.luciora.bridge.NativeRenderer;
import dev.luciora.client.renderpearl.CommandTape;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.terrain.RetainedTerrain;
import dev.luciora.client.terrain.TerrainCapture;
import net.minecraft.client.renderer.LevelRenderer;

public final class WorldResources implements LucioraGpuDevice.WorldResources {
    private final RetainedTerrain terrain = new RetainedTerrain();

    public WorldResources() {
        TerrainCapture.invalidate();
        TerrainCapture.activate(true);
    }

    @Override
    public CommandTape.TerrainView capture(LevelRenderer level, NativeRenderer renderer, CommandTape batch, boolean needsDrawIds) {
        return terrain.capture(level, renderer, batch, needsDrawIds);
    }

    @Override
    public void drainClosed(CommandTape tape) {
        terrain.drainClosed(tape);
    }

    @Override
    public void retire(NativeRenderer renderer, CommandTape tape) {
        TerrainCapture.invalidate();
        terrain.retire(renderer, tape);
    }

    @Override
    public void close(NativeRenderer renderer) {
        terrain.retire();
        TerrainCapture.activate(false);
        RetainedModelManager.onDeviceClose(renderer);
    }
}
