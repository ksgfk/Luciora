package dev.luciora.harness;

import dev.luciora.diagnostics.SceneTelemetry;
import dev.luciora.harness.benchmark.Benchmark;

import java.nio.file.Path;

import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientTickEvents;
import net.fabricmc.fabric.api.resource.v1.ResourceLoader;
import net.fabricmc.fabric.api.resource.v1.pack.PackActivationType;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.resources.Identifier;

public final class HarnessClient implements ClientModInitializer {
    @Override
    public void onInitializeClient() {
        if (FabricLoader.getInstance().isModLoaded("luciora")) {
            SceneTelemetry.depthViews(Integer.getInteger("luciora.harness.depthPasses", 0));
        }
        if (Boolean.getBoolean("luciora.harness.terrainRegression")) {
            ClientTickEvents.END_CLIENT_TICK.register(new TerrainRegressionProbe()::tick);
        } else if (Boolean.getBoolean("luciora.harness.scene")) {
            if (System.getProperty("luciora.harness.conflict") != null) {
                ConflictProbe.install();
            }
            if (SceneProbe.PBR && !ResourceLoader.registerBuiltinPack(Identifier.parse("luciora-harness:pbr"), FabricLoader.getInstance().getModContainer("luciora-harness").orElseThrow(), PackActivationType.ALWAYS_ENABLED)) {
                throw new IllegalStateException("Missing PBR fixture pack");
            }
            ClientTickEvents.END_CLIENT_TICK.register(new SceneProbe()::tick);
        } else if (System.getProperty("luciora.harness.benchmark") != null) {
            Benchmark.initialize(Path.of(System.getProperty("luciora.harness.benchmark")));
        }
    }
}
