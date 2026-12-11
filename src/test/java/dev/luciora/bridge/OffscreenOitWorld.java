package dev.luciora.bridge;

import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.textures.GpuSampler;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.client.pipeline.WorldAttachment;
import dev.luciora.client.pipeline.WorldFrameGraph;
import dev.luciora.client.pipeline.WorldOitCollector;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.util.HashMap;
import java.util.Map;
import java.util.function.BiConsumer;
import net.minecraft.client.renderer.oit.OitStage;
import net.minecraft.client.renderer.pipeline.RenderPipelines;
import net.minecraft.resources.Identifier;

/** Keeps the intermediate OIT textures available for independent stage readback. */
final class OffscreenOitWorld implements AutoCloseable {
    private static final String DISCARD = "#version 450\nlayout(location=0) out vec4 color; void main() { discard; }";

    private final LucioraGpuDevice device;
    private final CompiledRenderPipeline copy, cull, composite;

    OffscreenOitWorld(LucioraGpuDevice device, boolean keepCulledInput) {
        this.device = device;
        var overrides = new HashMap<Identifier, String>();
        if (keepCulledInput)
            overrides.put(Identifier.parse("minecraft:shaders/core/blit_depth_bounds.fsh"), DISCARD);
        overrides.put(Identifier.parse("minecraft:shaders/core/oit_depth_bounds_cull.fsh"), DISCARD);
        overrides.put(Identifier.parse("minecraft:shaders/core/oit_composite.fsh"), DISCARD);
        try (var source = new NativeRenderPearlTest.Sources(overrides)) {
            copy = TestPipelines.compile(device, RenderPipelines.BLIT_DEPTH_BOUNDS, source, Runnable::run).join().finishCompile();
            cull = TestPipelines.compile(device, RenderPipelines.OIT_DEPTH_BOUNDS_CULL, source, Runnable::run).join().finishCompile();
            composite = TestPipelines.compile(device, RenderPipelines.OIT_COMPOSITE, source, Runnable::run).join().finishCompile();
        }
    }

    void record(RenderPassDescriptor main, GpuTextureView bounds, GpuTextureView culled, GpuTexture first, GpuTexture second,
                GpuTexture accumulated, GpuSampler sampler, BiConsumer<OitStage, RenderPass> geometry) {
        var attachments = Map.of(WorldAttachment.DEPTH_BOUNDS, bounds.texture(), WorldAttachment.CULLED_BOUNDS, culled.texture(),
                                 WorldAttachment.TRANSMITTANCE_0, first, WorldAttachment.TRANSMITTANCE_1, second, WorldAttachment.ACCUMULATION, accumulated);
        device.recordWorldNode(main, attachments, null, WorldFrameGraph.MAIN, () -> {
            try (var a = device.createTextureView(first); var b = device.createTextureView(second);
                 var sum = device.createTextureView(accumulated)) {
                WorldOitCollector.record(device, main, bounds, culled, a, b, sum, copy, cull, composite, pass -> {}, geometry);
            }
        });
    }

    @Override
    public void close() {
        copy.close();
        cull.close();
        composite.close();
    }
}
