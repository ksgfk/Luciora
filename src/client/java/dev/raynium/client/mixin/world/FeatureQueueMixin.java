package dev.raynium.client.mixin.world;

import com.mojang.renderpearl.api.commands.RenderPass;
import dev.raynium.client.pipeline.WorldRenderQueue;
import net.minecraft.client.renderer.feature.FeatureRenderDispatcher;
import net.minecraft.client.renderer.oit.OitStage;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(FeatureRenderDispatcher.PreparedFrame.class)
abstract class FeatureQueueMixin {
    @Inject(method = "executeSolid", at = @At("HEAD"))
    private void raynium$solid(RenderPass pass, CallbackInfo ci) {
        WorldRenderQueue.SOLID_FEATURES.mark(pass);
    }
    @Inject(method = "executeTranslucent", at = @At("HEAD"))
    private void raynium$translucent(RenderPass pass, CallbackInfo ci) {
        WorldRenderQueue.TRANSLUCENT_BEFORE_TERRAIN.mark(pass);
    }
    @Inject(method = "executeTranslucentAfterTerrain", at = @At("HEAD"))
    private void raynium$afterTerrain(RenderPass pass, CallbackInfo ci) {
        WorldRenderQueue.TRANSLUCENT_AFTER_TERRAIN.mark(pass);
    }
    @Inject(method = "executeOit", at = @At("HEAD"))
    private void raynium$oit(OitStage stage, RenderPass pass, CallbackInfo ci) {
        WorldRenderQueue.TRANSLUCENT_BEFORE_TERRAIN.mark(pass, stage);
    }
    @Inject(method = "executeWaterMask", at = @At("HEAD"))
    private void raynium$water(RenderPass pass, CallbackInfo ci) {
        WorldRenderQueue.WATER_MASK.mark(pass);
    }
    @Inject(method = "executeOutline", at = @At("HEAD"))
    private void raynium$outline(RenderPass pass, CallbackInfo ci) {
        WorldRenderQueue.OUTLINE.mark(pass);
    }
    @Inject(method = "executeSeeThrough", at = @At("HEAD"))
    private void raynium$seeThrough(RenderPass pass, CallbackInfo ci) {
        WorldRenderQueue.SEE_THROUGH.mark(pass);
    }
    @Inject(method = "executeAlwaysOnTop", at = @At("HEAD"))
    private void raynium$alwaysOnTop(RenderPass pass, CallbackInfo ci) {
        WorldRenderQueue.ALWAYS_ON_TOP.mark(pass);
    }
}
