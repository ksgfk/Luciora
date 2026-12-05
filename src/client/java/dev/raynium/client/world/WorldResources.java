package dev.raynium.client.world;

import dev.raynium.bridge.NativeRenderer;
import dev.raynium.client.renderpearl.CommandTape;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import dev.raynium.client.terrain.RetainedTerrain;
import dev.raynium.client.terrain.TerrainCapture;
import net.minecraft.client.renderer.LevelRenderer;

public final class WorldResources implements RayniumGpuDevice.WorldResources {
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
