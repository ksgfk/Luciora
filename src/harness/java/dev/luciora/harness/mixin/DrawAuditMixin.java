package dev.luciora.harness.mixin;

import java.util.Collection;
import java.util.HashMap;

import com.mojang.renderpearl.frontend.FrontendRenderPass;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import dev.luciora.harness.DrawAudit;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(FrontendRenderPass.class)
abstract class DrawAuditMixin {
    @Shadow public FrontendRenderPipeline boundPipeline;
    @Shadow @Final protected HashMap<String, Object> uniforms;

    @Inject(method = "drawMultipleIndexed", at = @At("RETURN"), require = 1)
    private void lucioraHarness$multiple(Collection<?> draws, Collection<String> dynamic, Object userData, CallbackInfo ci) {
        if (!boundPipeline.uniformIndices().containsKey("TerrainVertexBuffer")) {
            for (int i = 0; i < draws.size(); i++) {
                DrawAudit.draw(boundPipeline, uniforms);
            }
        }
    }

    @Inject(method = {"draw", "drawIndexed", "drawIndirect", "drawIndexedIndirect"}, at = @At("RETURN"), require = 4)
    private void lucioraHarness$count(CallbackInfo ci) {
        DrawAudit.draw(boundPipeline, uniforms);
    }
}
