package dev.luciora.client.pipeline;

import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.util.function.BiConsumer;
import java.util.function.Consumer;
import net.minecraft.client.renderer.RenderPassLayouts;
import net.minecraft.client.renderer.oit.OitStage;

public final class WorldOitCollector {
    private WorldOitCollector() {}

    public static void record(LucioraGpuDevice device, RenderPassDescriptor main, GpuTextureView bounds, GpuTextureView culled,
                              GpuTextureView first, GpuTextureView second, GpuTextureView accumulated,
                              CompiledRenderPipeline copy, CompiledRenderPipeline cull, CompiledRenderPipeline composite,
                              Consumer<RenderPass> defaults, BiConsumer<OitStage, RenderPass> geometry) {
        var descriptor = RenderPassDescriptor.builder(RenderPassLayouts.OIT);
        main.attachments().forEach(descriptor::withAttachment);
        descriptor.withAttachment(bounds);
        descriptor.withAttachment(culled);
        descriptor.withAttachment(first);
        descriptor.withAttachment(second);
        descriptor.withAttachment(accumulated);
        try (var pass = device.createCommandEncoder().createRenderPass(descriptor.build(main.renderArea()))) {
            defaults.accept(pass);
            pass.setUniform("DepthBoundsSampler", bounds);
            pass.setUniform("Bins0", first);
            pass.setUniform("Bins1", second);
            for (var stage : OitStage.values()) {
                geometry.accept(stage, pass);
                pass.nextSubpass();
                if (stage == OitStage.DEPTH_BOUNDS) {
                    pass.setPipeline(copy);
                    pass.draw(3, 1, 0, 0);
                    pass.setPipeline(cull);
                    pass.draw(3, 1, 0, 0);
                    pass.setUniform("DepthBoundsSampler", culled);
                    pass.nextSubpass();
                }
            }
            pass.setUniform("AccumulateSampler", accumulated);
            pass.setPipeline(composite);
            pass.draw(3, 1, 0, 0);
        }
    }
}
