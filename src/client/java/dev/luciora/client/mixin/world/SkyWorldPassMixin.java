package dev.luciora.client.mixin.world;

import com.mojang.renderpearl.api.commands.RenderPass;
import dev.luciora.client.pipeline.WorldRenderQueue;
import net.minecraft.client.renderer.SkyRenderer;
import net.minecraft.client.renderer.state.level.SkyRenderState;
import org.joml.Vector4f;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(SkyRenderer.class)
abstract class SkyWorldPassMixin {
    @Inject(method = "render", at = @At("HEAD"))
    private void luciora$sky(SkyRenderState state, RenderPass pass, Vector4f fogColor, CallbackInfo ci) {
        WorldRenderQueue.SKY.mark(pass);
    }
}
