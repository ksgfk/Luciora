package dev.luciora.client.mixin.backend;

import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import dev.luciora.client.world.Pipelines;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(FrontendRenderPipeline.class)
abstract class PipelineMixin {
    @Inject(method = "close", at = @At("HEAD"))
    private void luciora$close(CallbackInfo ci) {
        Pipelines.close((FrontendRenderPipeline) (Object) this);
    }
}
