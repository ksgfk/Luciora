package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.pipeline.PipelineCache;
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.world.Pipelines;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(PipelineCache.class)
abstract class PipelineCacheMixin {
    @Shadow
    @Final
    private ShaderSource shaderSource;

    @Inject(method = "get(Lcom/mojang/blaze3d/pipeline/PipelineCache$Key;)Lcom/mojang/renderpearl/api/pipeline/CompiledRenderPipeline;", at = @At("RETURN"))
    private void luciora$resolve(PipelineCache.Key key, CallbackInfoReturnable<CompiledRenderPipeline> result) {
        Pipelines.resolve(result.getReturnValue(), key.pipeline(), shaderSource);
    }

    @Inject(method = "close", at = @At("HEAD"))
    private void luciora$close(CallbackInfo ci) {
        Pipelines.removeSource(shaderSource);
        if (RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device) {
            device.retireShaderSource(shaderSource);
        }
    }
}
