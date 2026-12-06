package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.llamalad7.mixinextras.sugar.Local;
import com.mojang.renderpearl.api.commands.RenderPass;
import dev.luciora.client.pipeline.WorldRenderQueue;
import net.minecraft.client.renderer.CloudRenderer;
import net.minecraft.client.renderer.oit.OitStage;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(CloudRenderer.class)
abstract class CloudWorldQueueMixin {
    @ModifyExpressionValue(method = "renderOit", at = @At(value = "INVOKE",
                                                          target = "Lnet/minecraft/client/renderer/oit/OitRenderPassProvider;createRenderPass(Lnet/minecraft/client/renderer/oit/OitStage;Ljava/util/function/Supplier;Lnet/minecraft/client/renderer/oit/OitRenderPassProvider$Parameters;)Lcom/mojang/renderpearl/api/commands/RenderPass;"))
    private RenderPass
    luciora$clouds(RenderPass pass, @Local(argsOnly = true) OitStage stage) {
        WorldRenderQueue.CLOUDS.mark(pass, stage);
        return pass;
    }
}
