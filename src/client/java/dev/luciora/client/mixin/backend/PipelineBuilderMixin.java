package dev.luciora.client.mixin.backend;

import com.mojang.blaze3d.pipeline.PipelineBuilder;
import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.renderpearl.api.device.GpuDevice;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(PipelineBuilder.class)
abstract class PipelineBuilderMixin {
    @Shadow @Final private GpuDevice device;

    @Inject(method = "compilePipeline(Lcom/mojang/blaze3d/pipeline/RenderPipeline;Lcom/mojang/renderpearl/api/pipeline/RenderPassLayout$Subpass;Lcom/mojang/blaze3d/pipeline/ShaderSource;)Lcom/mojang/renderpearl/api/pipeline/CompiledRenderPipeline$Pending;", at = @At("HEAD"), cancellable = true)
    private void luciora$compile(RenderPipeline pipeline, RenderPassLayout.Subpass subpass, ShaderSource source,
                                 CallbackInfoReturnable<CompiledRenderPipeline.Pending> result) {
        if (device instanceof LucioraGpuDevice gpu)
            result.setReturnValue(gpu.compilePipeline(pipeline, subpass, source, Runnable::run).join());
    }
}
