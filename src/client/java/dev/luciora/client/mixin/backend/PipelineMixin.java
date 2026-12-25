package dev.luciora.client.mixin.backend;

import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import dev.luciora.client.world.Pipelines;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(FrontendRenderPipeline.class)
abstract class PipelineMixin implements Pipelines.Tracked {
    @Unique
    private volatile Pipelines.Info luciora$info;

    @Override
    public Pipelines.Info luciora$info() {
        return luciora$info;
    }

    @Override
    public void luciora$info(Pipelines.Info info) {
        luciora$info = info;
    }

    @Inject(method = "close", at = @At("HEAD"))
    private void luciora$close(CallbackInfo ci) {
        luciora$info = null;
    }
}
