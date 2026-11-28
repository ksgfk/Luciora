package dev.raynium.client.pipeline;

import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.textures.GpuSampler;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import java.util.function.Consumer;
import java.util.function.Supplier;
import net.minecraft.client.renderer.oit.OitRenderPassProvider;
import net.minecraft.client.renderer.oit.OitStage;

public final class WorldOitCollector {
    private WorldOitCollector() {}

    public static RenderPass open(RayniumGpuDevice device, OitStage stage, Supplier<String> label, OitRenderPassProvider.Parameters params,
                                  Consumer<RenderPass> defaults, GpuSampler nearest) {
        var bounds = params.depthBoundsTargetView;
        var coeff0 = params.transmittanceTargetViews[0];
        var coeff1 = params.transmittanceTargetViews[1];
        var accumulated = params.accumulateTargetView;
        var depth = params.depthTextureView;
        var pass = device.openWorldStage(() -> {
            var target = RenderPassDescriptor.builder(label).withDepthAttachment(depth);
            return switch (stage) {
                case DEPTH_BOUNDS -> target.withColorAttachment(bounds).build();
                case TRANSMITTANCE -> target.withColorAttachment(coeff0).withColorAttachment(coeff1).build();
                case ACCUMULATE -> target.withColorAttachment(accumulated).build();
            };
        });
        try {
            defaults.accept(pass);
            if (stage == OitStage.ACCUMULATE) {
                pass.setUniform("Coeff0", coeff0, nearest);
                pass.setUniform("Coeff1", coeff1, nearest);
            }
            if (stage != OitStage.DEPTH_BOUNDS) pass.setUniform("DepthBoundsSampler", bounds, nearest);
            return pass;
        } catch (RuntimeException | Error failure) {
            pass.close();
            throw failure;
        }
    }
}
