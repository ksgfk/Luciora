package dev.luciora.client.terrain;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuSampler;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import com.mojang.renderpearl.util.TextureViewAndSampler;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.diagnostics.LucioraTelemetry;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.ChunkSectionsToRender;
import net.minecraft.client.renderer.oit.OitStage;

/** Records the captured resident view in the order of Minecraft's terrain groups and OIT callbacks. */
public final class WorldTerrainCollector {
    private WorldTerrainCollector() {}

    public static void collect(ChunkSectionsToRender sections, ChunkSectionLayer[] layers, RenderPass pass, GpuSampler sampler,
                               GpuTextureView atlas, GpuTextureView light, ChunkSectionsToRender.ImprovedFogTextures fog,
                               boolean wireframe, OitStage stage, boolean waterMask) {
        var owner = (RetainedTerrain.ViewOwner)sections;
        var view = owner.luciora$view();
        boolean indirect = sections instanceof ChunkSectionsToRender.DrawIndirect;
        var atlasBinding = new TextureViewAndSampler(atlas, sampler);
        var linear = RenderSystem.getSamplerCache().getClampToEdge(FilterMode.LINEAR);
        var lightBinding = new TextureViewAndSampler(light, linear);
        GpuBufferSlice transform = null;
        for (var layer : layers) {
            boolean cloudsInFog = fog != null && fog.cloudsView() != null;
            var selected = layer.pipeline(indirect, fog != null, cloudsInFog, wireframe, stage, waterMask);
            LucioraTelemetry.onPipelineSelected(selected);
            // Both submission policies use the resident multidraw vertex and instance layouts.
            var compiled = RenderSystem.getCompiledPipeline(layer.pipeline(true, fog != null, cloudsInFog, wireframe, stage, waterMask), pass.activeSubpass());
            boolean override = RenderSystem.getDevice() instanceof LucioraGpuDevice && LucioraGpuDevice.hasResidentTerrain(compiled);
            if (override) {
                if (transform == null)
                    transform = RenderSystem.getDynamicUniforms().writeTerrainTransform(owner.luciora$modelView(), atlas.getWidth(0), atlas.getHeight(0));
                pass.setPipeline(compiled);
                pass.setUniform("TerrainUniform", transform);
                pass.setUniform("Sampler0", atlas, sampler);
                pass.setUniform("Sampler2", light, linear);
                if (fog != null) {
                    var nearest = RenderSystem.getSamplerCache().getClampToEdge(FilterMode.NEAREST);
                    pass.setUniform("SkySampler", fog.skyView(), nearest);
                    if (cloudsInFog) {
                        pass.setUniform("CloudsSampler", fog.cloudsView(), nearest);
                        pass.setUniform("CloudsDepthSampler", fog.cloudsDepthView(), nearest);
                    }
                }
            }
            LucioraGpuDevice.recordTerrainStage(pass, view, stage == null ? layer.ordinal() : 3 + stage.ordinal(), atlasBinding, lightBinding, override);
        }
    }
}
