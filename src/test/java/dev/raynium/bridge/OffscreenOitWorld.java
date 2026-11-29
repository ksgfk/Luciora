package dev.raynium.bridge;

import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.textures.GpuSampler;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.raynium.client.pipeline.WorldAttachment;
import dev.raynium.client.pipeline.WorldFrameGraph;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import java.util.HashMap;
import java.util.Map;
import net.minecraft.client.renderer.RenderPipelines;
import net.minecraft.resources.Identifier;

/** Keeps the intermediate OIT textures available for independent stage readback. */
final class OffscreenOitWorld implements AutoCloseable {
    private static final String DISCARD = "#version 450\nlayout(location=0) out vec4 color; void main() { discard; }";

    private final RayniumGpuDevice device;
    private final CompiledRenderPipeline copy, cull, composite;

    OffscreenOitWorld(RayniumGpuDevice device, boolean keepCulledInput) {
        this.device = device;
        var overrides = new HashMap<Identifier, String>();
        if (keepCulledInput)
            overrides.put(Identifier.parse("minecraft:shaders/core/blit_screen.fsh"), DISCARD);
        overrides.put(Identifier.parse("minecraft:shaders/core/oit_depth_bounds_cull.fsh"), DISCARD);
        overrides.put(Identifier.parse("minecraft:shaders/core/oit_composite.fsh"), DISCARD);
        try (var source = new NativeRenderPearlTest.Sources(overrides)) {
            copy = device.compilePipeline(RenderPipelines.BLIT_DEPTH_BOUNDS, source, Runnable::run).join().finishCompile();
            cull = device.compilePipeline(RenderPipelines.OIT_DEPTH_BOUNDS_CULL, source, Runnable::run).join().finishCompile();
            composite = device.compilePipeline(RenderPipelines.OIT_COMPOSITE, source, Runnable::run).join().finishCompile();
        }
    }

    void record(RenderPassDescriptor main, GpuTextureView bounds, GpuTextureView culled, GpuTexture first, GpuTexture second,
                GpuTexture accumulated, GpuSampler sampler, Runnable geometry) {
        var attachments = Map.of(WorldAttachment.DEPTH_BOUNDS, bounds.texture(), WorldAttachment.CULLED_BOUNDS, culled.texture(),
                                 WorldAttachment.TRANSMITTANCE_0, first, WorldAttachment.TRANSMITTANCE_1, second, WorldAttachment.ACCUMULATION, accumulated);
        device.recordWorldNode(main, attachments, null, WorldFrameGraph.MAIN, () -> {
            var copyTarget = RenderPassDescriptor.builder(() -> "offscreen bounds").withColorAttachment(culled).build();
            try (var pass = device.openWorldStage(copyTarget)) {
                pass.setPipeline(copy);
                pass.setUniform("InSampler", bounds, sampler);
                pass.draw(3, 1, 0, 0);
            }
            try (var pass = device.openWorldStage(main)) {
                pass.setPipeline(cull);
                pass.draw(3, 1, 0, 0);
                pass.setPipeline(composite);
                pass.draw(3, 1, 0, 0);
            }
            geometry.run();
        });
    }

    @Override
    public void close() {
        copy.close();
        cull.close();
        composite.close();
    }
}
