package dev.luciora.harness.mixin.benchmark;

import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.textures.GpuSampler;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.harness.benchmark.BenchmarkSession;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.chunk.ChunkSectionLayerGroup;
import net.minecraft.client.renderer.chunk.ChunkSectionsToRender;
import net.minecraft.client.renderer.oit.OitRenderPassProvider;
import net.minecraft.client.renderer.oit.OitStage;
import org.joml.Matrix4fc;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(LevelRenderer.class)
abstract class BenchmarkReferenceTerrainMixin {
    @WrapMethod(method = {"prepareChunkRenders", "prepareChunkRendersIndirect"})
    private ChunkSectionsToRender lucioraHarness$prepareTerrain(Matrix4fc matrix, boolean sorted, Operation<ChunkSectionsToRender> original) {
        var timing = BenchmarkSession.referenceTerrainTiming();
        if (timing == null) return original.call(matrix, sorted);
        long start = timing.beginTerrain();
        try {
            return original.call(matrix, sorted);
        } finally {
            timing.endTerrain(start);
        }
    }

    @WrapOperation(method = {"executeSolid", "executeClassicTransparency"}, require = 2,
                   at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/chunk/ChunkSectionsToRender;renderGroup(Lnet/minecraft/client/renderer/chunk/ChunkSectionLayerGroup;Lcom/mojang/renderpearl/api/commands/RenderPass;Lcom/mojang/renderpearl/api/textures/GpuSampler;Lcom/mojang/renderpearl/api/textures/GpuTextureView;Z)V"))
    private void lucioraHarness$drawTerrain(ChunkSectionsToRender terrain, ChunkSectionLayerGroup group, RenderPass pass, GpuSampler sampler,
                                           GpuTextureView atlas, boolean wireframe, Operation<Void> original) {
        var timing = BenchmarkSession.referenceTerrainTiming();
        if (timing == null) {
            original.call(terrain, group, pass, sampler, atlas, wireframe);
            return;
        }
        long start = timing.beginTerrain();
        try {
            original.call(terrain, group, pass, sampler, atlas, wireframe);
        } finally {
            timing.endTerrain(start);
        }
    }

    @WrapOperation(method = "executeOit",
                   at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/chunk/ChunkSectionsToRender;renderOit(Lcom/mojang/renderpearl/api/textures/GpuSampler;Lnet/minecraft/client/renderer/oit/OitStage;Lnet/minecraft/client/renderer/oit/OitRenderPassProvider$Parameters;Lcom/mojang/renderpearl/api/textures/GpuTextureView;Lcom/mojang/renderpearl/api/textures/GpuTextureView;)V"))
    private void lucioraHarness$drawOitTerrain(ChunkSectionsToRender terrain, GpuSampler sampler, OitStage stage, OitRenderPassProvider.Parameters params,
                                              GpuTextureView atlas, GpuTextureView lightmap, Operation<Void> original) {
        var timing = BenchmarkSession.referenceTerrainTiming();
        if (timing == null) {
            original.call(terrain, sampler, stage, params, atlas, lightmap);
            return;
        }
        long start = timing.beginTerrain();
        try {
            original.call(terrain, sampler, stage, params, atlas, lightmap);
        } finally {
            timing.endTerrain(start);
        }
    }
}
