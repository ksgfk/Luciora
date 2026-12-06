package dev.luciora.client.pipeline;

import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.textures.GpuSampler;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.util.function.Consumer;
import net.minecraft.client.renderer.oit.OitRenderPassProvider;
import net.minecraft.client.renderer.oit.OitStage;

public final class WorldOitCollector {
    private WorldOitCollector() {}

    public static RenderPass open(LucioraGpuDevice device, OitStage stage, OitRenderPassProvider.Parameters params,
                                  Consumer<RenderPass> defaults, GpuSampler nearest) {
        var bounds = params.depthBoundsTargetView;
        var coeff0 = params.transmittanceTargetViews[0];
        var coeff1 = params.transmittanceTargetViews[1];
        var pass = device.openWorldStage();
        try {
            defaults.accept(pass);
            if (stage == OitStage.ACCUMULATE) {
                pass.setUniform("Coeff0", coeff0, nearest);
                pass.setUniform("Coeff1", coeff1, nearest);
            }
            if (stage != OitStage.DEPTH_BOUNDS)
                pass.setUniform("DepthBoundsSampler", bounds, nearest);
            return pass;
        } catch (RuntimeException | Error failure) {
            pass.close();
            throw failure;
        }
    }
}
