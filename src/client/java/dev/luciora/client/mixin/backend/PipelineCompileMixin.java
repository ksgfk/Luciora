package dev.luciora.client.mixin.backend;

import com.llamalad7.mixinextras.sugar.Local;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.frontend.FrontendGpuDevice;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import dev.luciora.client.world.Pipelines;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(FrontendGpuDevice.class)
abstract class PipelineCompileMixin {
    @Inject(method = "lambda$compilePipeline$0", at = @At("RETURN"))
    private static void luciora$compiled(CallbackInfoReturnable<CompiledRenderPipeline> result,
                                          @Local(argsOnly = true) CompiledRenderPipeline.CreateInfo info) {
        if (result.getReturnValue() instanceof FrontendRenderPipeline pipeline) {
            Pipelines.compiled(pipeline, info.depthStencilState());
        }
    }
}
