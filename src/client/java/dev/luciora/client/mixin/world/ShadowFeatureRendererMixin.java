package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.systems.RenderSystem;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.world.ModelFastTrack;
import dev.luciora.client.world.ShadowFastTrack;
import dev.luciora.client.world.WorldModelCaptureScope;
import java.util.List;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.feature.FeatureFrameContext;
import net.minecraft.client.renderer.feature.ShadowFeatureRenderer;
import net.minecraft.client.renderer.oit.OitStage;
import net.minecraft.client.renderer.rendertype.RenderType;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(ShadowFeatureRenderer.class)
abstract class ShadowFeatureRendererMixin {
    @Shadow
    @Final
    private static RenderType SHADOW_RENDER_TYPE;

    @Inject(method = "buildGroup", at = @At("HEAD"), cancellable = true)
    private void luciora$prepareShadows(FeatureFrameContext context, List<ShadowFeatureRenderer.Submit> submits, CallbackInfo ci) {
        if (!WorldModelCaptureScope.isActive() || !(RenderSystem.getDevice() instanceof LucioraGpuDevice device))
            return;
        var group = ((ModelFastTrack.FeatureRendererAccess)this).luciora$currentGroupAccess();
        var prepared = group.luciora$prepareRenderType(SHADOW_RENDER_TYPE);
        var oit = prepared.pipelineProvider();
        if (!device.supportsInstanced(oit.apply(null), "shadow"))
            return;
        if (Minecraft.getInstance().gameRenderer.useImprovedTransparency() && oit.apply(OitStage.DEPTH_BOUNDS) != null &&
            !(device.supportsInstanced(oit.apply(OitStage.DEPTH_BOUNDS), "shadow") &&
              device.supportsInstanced(oit.apply(OitStage.TRANSMITTANCE), "shadow") &&
              device.supportsInstanced(oit.apply(OitStage.ACCUMULATE), "shadow")))
            return;
        group.luciora$extension().addShadow(new ShadowFastTrack(prepared, submits, device.currentBatch()));
        ci.cancel();
    }
}
