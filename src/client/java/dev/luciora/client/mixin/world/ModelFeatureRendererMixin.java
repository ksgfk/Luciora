package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.blaze3d.vertex.DefaultVertexFormat;
import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.world.ModelFastTrack;
import dev.luciora.client.world.PartMotion;
import dev.luciora.client.world.WorldModelCaptureScope;
import net.minecraft.client.Minecraft;
import net.minecraft.client.model.Model;
import net.minecraft.client.renderer.feature.ModelFeatureRenderer;
import net.minecraft.client.renderer.oit.OitStage;
import net.minecraft.client.renderer.rendertype.PreparedRenderType;
import net.minecraft.client.renderer.rendertype.RenderType;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.resources.palette.PalettedTextureManager;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(ModelFeatureRenderer.class)
abstract class ModelFeatureRendererMixin {
    @Shadow
    @Final
    private PoseStack poseStack;
    @Unique
    private final ModelFastTrack.ModelSink luciora$sink = new ModelFastTrack.ModelSink();

    @Inject(method = "prepareModel", at = @At("HEAD"), cancellable = true)
    private <S> void luciora$fastPrepareModel(ModelFeatureRenderer.Submit<S> submit, CallbackInfo ci) {
        if (!WorldModelCaptureScope.isActive())
            return;
        if (!(RenderSystem.getDevice() instanceof LucioraGpuDevice device))
            return;
        if (submit.sheetedDecalPose() != null || submit.uvMapping() != null &&
                (!PartMotion.active() || !(submit.uvMapping() instanceof TextureAtlasSprite) && !(submit.uvMapping() instanceof PalettedTextureManager.Handle)))
            return;
        RenderType renderType = submit.renderType();
        if (renderType.format() != DefaultVertexFormat.ENTITY || renderType.primitiveTopology() != PrimitiveTopology.QUADS)
            return;
        boolean useOit = Minecraft.getInstance().gameRenderer.useImprovedTransparency();
        if (renderType.sortOnUpload() && !useOit)
            return;

        ModelFastTrack.GroupAccess group = ((ModelFastTrack.FeatureRendererAccess)this).luciora$currentGroupAccess();
        PreparedRenderType prepared = group.luciora$prepareRenderType(renderType);
        var provider = prepared.pipelineProvider();
        if (!device.supportsInstanced(provider.apply(null), "entity") ||
            useOit && provider.apply(OitStage.DEPTH_BOUNDS) != null && !ModelFastTrack.supportsOitInstanced(device, provider)) {
            return;
        }

        this.poseStack.last().set(submit.pose());
        PartMotion.prepare(submit, submit.uvMapping());
        luciora$sink.begin(device, group, renderType, prepared, submit.uvMapping());
        ModelFastTrack.beginCapture(luciora$sink);
        try {
            Model<? super S> model = submit.model();
            model.setupAnim(submit.state());
            model.renderToBuffer(this.poseStack, luciora$sink, submit.lightCoords(), submit.overlayCoords(), submit.tintedColor());
        } finally {
            ModelFastTrack.endCapture();
            luciora$sink.end();
        }
        ci.cancel();
    }
}
