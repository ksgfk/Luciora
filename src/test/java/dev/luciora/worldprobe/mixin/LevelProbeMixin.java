package dev.luciora.worldprobe.mixin;

import com.llamalad7.mixinextras.sugar.Local;
import com.mojang.blaze3d.framegraph.FrameGraphBuilder;
import dev.luciora.worldprobe.WorldIntegrationProbe;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.LevelTargetBundle;
import net.minecraft.client.renderer.SubmitNodeCollector;
import net.minecraft.client.renderer.state.level.LevelRenderState;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(LevelRenderer.class)
abstract class LevelProbeMixin {
    @Shadow
    @Final
    private LevelTargetBundle targets;

    private static final String MAIN = "Lnet/minecraft/client/renderer/LevelRenderer;addMainPass(Lcom/mojang/blaze3d/framegraph/FrameGraphBuilder;Lnet/minecraft/client/renderer/feature/FeatureRenderDispatcher$PreparedFrame;Lcom/mojang/renderpearl/api/buffers/GpuBufferSlice;Lnet/minecraft/client/renderer/chunk/ChunkSectionsToRender;Z)V";

    @Inject(method = "render", at = @At(value = "INVOKE", ordinal = 1, target = "Lcom/mojang/blaze3d/framegraph/FrameGraphBuilder;importExternal(Ljava/lang/String;Ljava/lang/Object;)Lcom/mojang/blaze3d/resource/ResourceHandle;"))
    private void lucioraProbe$beforeClear(CallbackInfo ci, @Local FrameGraphBuilder graph) {
        WorldIntegrationProbe.beforeClear(graph, targets);
    }

    @Inject(method = "render", at = @At(value = "INVOKE", target = MAIN))
    private void lucioraProbe$beforeMain(CallbackInfo ci, @Local FrameGraphBuilder graph) {
        WorldIntegrationProbe.beforeMain(graph, targets);
    }

    @Inject(method = "render", at = @At(value = "INVOKE", target = MAIN, shift = At.Shift.AFTER))
    private void lucioraProbe$afterMain(CallbackInfo ci, @Local FrameGraphBuilder graph) {
        WorldIntegrationProbe.afterMain(graph, targets);
    }

    @Inject(method = "executeOit", at = @At("HEAD"))
    private void lucioraProbe$countOit(CallbackInfo ci) {
        WorldIntegrationProbe.executedOit();
    }

    @Inject(method = "submitFeatures", at = @At("TAIL"))
    private void lucioraProbe$submitClassicGeometry(LevelRenderState state, SubmitNodeCollector collector, boolean outline, CallbackInfo ci) {
        WorldIntegrationProbe.submitClassicGeometry(collector);
    }

    @Inject(method = "lambda$addMainPass$0", at = @At("TAIL"))
    private void lucioraProbe$drawCustomGeometry(CallbackInfo ci) {
        WorldIntegrationProbe.drawCustomGeometry();
    }
}
