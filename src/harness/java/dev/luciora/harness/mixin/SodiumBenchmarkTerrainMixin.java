package dev.luciora.harness.mixin;

import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.commands.RenderPass;
import dev.luciora.harness.benchmark.TerrainTimings;
import net.caffeinemc.mods.sodium.client.render.chunk.ChunkRenderMatrices;
import net.caffeinemc.mods.sodium.client.render.chunk.DefaultChunkRenderer;
import net.caffeinemc.mods.sodium.client.render.chunk.lists.ChunkRenderListIterable;
import net.caffeinemc.mods.sodium.client.render.chunk.terrain.DefaultTerrainRenderPasses;
import net.caffeinemc.mods.sodium.client.render.chunk.terrain.TerrainRenderPass;
import net.caffeinemc.mods.sodium.client.render.viewport.CameraTransform;
import net.caffeinemc.mods.sodium.client.util.FogParameters;
import net.minecraft.client.renderer.oit.OitStage;
import org.spongepowered.asm.mixin.Mixin;

@Mixin(DefaultChunkRenderer.class)
abstract class SodiumBenchmarkTerrainMixin {
    @WrapMethod(method = "render")
    private void lucioraHarness$terrain(ChunkRenderMatrices matrices, ChunkRenderListIterable lists, TerrainRenderPass layer,
                                        CameraTransform camera, FogParameters fog, boolean sorting, RenderPass pass,
                                        GpuBufferSlice projection, GpuBuffer transforms, OitStage stage, boolean wireframe,
                                        Operation<Void> original) {
        int bucket = layer == DefaultTerrainRenderPasses.SOLID ? TerrainTimings.SOLID
                : layer == DefaultTerrainRenderPasses.CUTOUT ? TerrainTimings.CUTOUT
                : layer == DefaultTerrainRenderPasses.TRANSLUCENT ? TerrainTimings.TRANSLUCENT : -1;
        if (bucket >= 0) {
            TerrainTimings.begin(pass, bucket);
        }
        original.call(matrices, lists, layer, camera, fog, sorting, pass, projection, transforms, stage, wireframe);
        if (bucket >= 0) {
            TerrainTimings.end(pass);
        }
    }
}
