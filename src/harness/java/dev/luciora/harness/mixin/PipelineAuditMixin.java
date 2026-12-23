package dev.luciora.harness.mixin;

import dev.luciora.harness.HarnessMode;
import com.mojang.blaze3d.pipeline.PipelineCache;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import dev.luciora.harness.DrawAudit;
import dev.luciora.harness.ConflictProbe;
import org.spongepowered.asm.mixin.injection.ModifyVariable;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(PipelineCache.class)
abstract class PipelineAuditMixin {
    @ModifyVariable(method = "get(Lcom/mojang/blaze3d/pipeline/PipelineCache$Key;)Lcom/mojang/renderpearl/api/pipeline/CompiledRenderPipeline;",
            at = @At("HEAD"), argsOnly = true)
    private PipelineCache.Key lucioraHarness$switch(PipelineCache.Key key) {
        return System.getProperty("luciora.harness.conflict") == null ? key
                : ConflictProbe.replace((PipelineCache) (Object) this, key);
    }

    @Inject(method = "get(Lcom/mojang/blaze3d/pipeline/PipelineCache$Key;)Lcom/mojang/renderpearl/api/pipeline/CompiledRenderPipeline;",
            at = @At("RETURN"), require = 1)
    private void lucioraHarness$resolve(PipelineCache.Key key, CallbackInfoReturnable<CompiledRenderPipeline> result) {
        if (HarnessMode.NATIVE) {
            DrawAudit.compiled(key.pipeline(), result.getReturnValue());
        }
    }

    @Inject(method = "close", at = @At("HEAD"), require = 1)
    private void lucioraHarness$close(CallbackInfo ci) {
        DrawAudit.closed();
    }
}
