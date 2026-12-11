package dev.luciora.client.mixin.world;

import com.mojang.renderpearl.api.commands.RenderPass;
import dev.luciora.client.pipeline.WorldRenderQueue;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.oit.OitStage;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(LevelRenderer.class)
abstract class CloudWorldQueueMixin {
    @Inject(method = "blitClouds", at = @At("HEAD"))
    private void luciora$clouds(OitStage stage, RenderPass pass, CallbackInfo ci) {
        WorldRenderQueue.CLOUDS.mark(pass, stage);
    }
}
