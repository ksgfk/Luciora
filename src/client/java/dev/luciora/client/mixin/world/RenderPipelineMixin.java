package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import dev.luciora.client.world.Pipelines;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(RenderPipeline.class)
abstract class RenderPipelineMixin {
    @Inject(method = "<init>", at = @At("RETURN"))
    private void luciora$register(CallbackInfo ci) {
        Pipelines.register((RenderPipeline) (Object) this);
    }
}
