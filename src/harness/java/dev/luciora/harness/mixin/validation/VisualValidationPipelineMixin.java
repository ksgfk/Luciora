package dev.luciora.harness.mixin.validation;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import dev.luciora.harness.validation.VisualValidation;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(RenderSystem.class)
abstract class VisualValidationPipelineMixin {
    @Inject(method = "getCompiledPipelineNullable", at = @At("HEAD"))
    private static void lucioraHarness$pipeline(RenderPipeline pipeline, RenderPassLayout.Subpass subpass, CallbackInfoReturnable<CompiledRenderPipeline> callback) {
        VisualValidation.pipeline(pipeline);
    }
}
