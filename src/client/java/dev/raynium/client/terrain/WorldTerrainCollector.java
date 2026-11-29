package dev.raynium.client.terrain;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuSampler;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import com.mojang.renderpearl.util.TextureViewAndSampler;
import dev.raynium.client.pipeline.WorldRenderQueue;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import dev.raynium.diagnostics.RayniumTelemetry;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.RenderPipelines;
import net.minecraft.client.renderer.chunk.ChunkSectionLayerGroup;
import net.minecraft.client.renderer.chunk.ChunkSectionsToRender;
import net.minecraft.client.renderer.oit.OitRenderPassProvider;
import net.minecraft.client.renderer.oit.OitStage;

/** Records the captured resident view in the order of Minecraft's terrain groups and OIT callbacks. */
public final class WorldTerrainCollector {
    private WorldTerrainCollector() {}

    public static void group(ChunkSectionsToRender sections, ChunkSectionLayerGroup group, RenderPass pass,
                             GpuSampler sampler, GpuTextureView atlas, boolean wire) {
        collect(sections, group, pass, sampler, atlas, Minecraft.getInstance().gameRenderer.lightmap(),
                wire ? RenderPipelines.WIREFRAME : null, wire ? RenderPipelines.WIREFRAME_MULTIDRAW : null, null, null);
    }

    public static void oit(ChunkSectionsToRender sections, GpuSampler sampler, OitStage stage, OitRenderPassProvider.Parameters params,
                           GpuTextureView atlas, GpuTextureView light) {
        try (var pass = OitRenderPassProvider.createRenderPass(stage, () -> "Terrain", params)) {
            collect(sections, ChunkSectionLayerGroup.TRANSLUCENT, pass, sampler, atlas, light,
                    RenderPipelines.OIT_TERRAIN.getPipeline(stage), RenderPipelines.OIT_TERRAIN_MULTIDRAW.getPipeline(stage), stage, params);
        }
    }

    private static void collect(ChunkSectionsToRender sections, ChunkSectionLayerGroup group, RenderPass pass, GpuSampler sampler,
                                GpuTextureView atlas, GpuTextureView light, RenderPipeline single, RenderPipeline multi,
                                OitStage stage, OitRenderPassProvider.Parameters params) {
        var owner = (RetainedTerrain.ViewOwner)sections;
        var view = owner.raynium$view();
        (group == ChunkSectionLayerGroup.OPAQUE ? WorldRenderQueue.SOLID_TERRAIN : WorldRenderQueue.TRANSLUCENT_TERRAIN).mark(pass, stage);
        boolean indirect = sections instanceof ChunkSectionsToRender.DrawIndirect;
        var atlasBinding = new TextureViewAndSampler(atlas, sampler);
        var linear = RenderSystem.getSamplerCache().getClampToEdge(FilterMode.LINEAR);
        var lightBinding = new TextureViewAndSampler(light, linear);
        GpuBufferSlice transform = null;
        for (var layer : group.layers()) {
            var selected = indirect ? multi : single;
            RayniumTelemetry.onPipelineSelected(selected == null ? layer.pipeline(indirect) : selected);
            // Both submission policies use the resident multidraw vertex and instance layouts.
            var compiled = RenderSystem.getCompiledPipeline(multi == null ? layer.pipeline(true) : multi);
            boolean override = RenderSystem.getDevice() instanceof RayniumGpuDevice device &&
                               device.nativeRenderer().usesVanillaWorld() && RayniumGpuDevice.hasResidentTerrain(compiled);
            if (override) {
                if (transform == null)
                    transform = RenderSystem.getDynamicUniforms().writeTerrainTransform(owner.raynium$modelView(), atlas.getWidth(0), atlas.getHeight(0));
                pass.setPipeline(compiled);
                pass.setUniform("TerrainUniform", transform);
                pass.setUniform("Sampler0", atlas, sampler);
                pass.setUniform("Sampler2", light, linear);
            }
            boolean bounds = stage != null && stage != OitStage.DEPTH_BOUNDS;
            boolean accumulate = stage == OitStage.ACCUMULATE;
            RayniumGpuDevice.recordTerrainStage(pass, view, stage == null ? layer.ordinal() : 3 + stage.ordinal(), atlasBinding, lightBinding,
                                                bounds ? params.depthBoundsTargetView : null, accumulate ? params.transmittanceTargetViews[0] : null,
                                                accumulate ? params.transmittanceTargetViews[1] : null, override);
        }
    }
}
