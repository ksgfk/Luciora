package dev.luciora.harness.mixin;

import com.llamalad7.mixinextras.sugar.Local;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.frontend.FrontendRenderPass;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import dev.luciora.harness.ConflictProbe;
import dev.luciora.harness.DrawAudit;

import java.util.HashMap;

import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(FrontendRenderPass.class)
abstract class DrawAuditMixin {
    @Shadow
    public FrontendRenderPipeline boundPipeline;
    @Shadow
    @Final
    protected HashMap<String, Object> uniforms;

    @Inject(method = "drawMultipleIndexed", at = @At(value = "INVOKE", target = "Lcom/mojang/renderpearl/backend/api/RenderPassBackend;drawIndexed(IIIII)V"), require = 1)
    private void lucioraHarness$multiple(CallbackInfo ci, @Local RenderPass.Draw<?> draw) {
        DrawAudit.indexed(boundPipeline, uniforms, draw.indexCount(), 1);
    }

    @Inject(method = "drawIndexed", at = @At("RETURN"), require = 1)
    private void lucioraHarness$indexed(int count, int instances, int first, int base, int firstInstance, CallbackInfo ci) {
        DrawAudit.indexed(boundPipeline, uniforms, count, instances);
    }

    @Inject(method = {"multiDrawIndexed(Ljava/nio/IntBuffer;III)V", "multiDrawIndexed(Lorg/lwjgl/PointerBuffer;Ljava/nio/IntBuffer;Ljava/nio/IntBuffer;I)V"}, at = @At("HEAD"), require = 2)
    private void lucioraHarness$batch(CallbackInfo ci) {
        DrawAudit.draw(boundPipeline, uniforms);
    }

    @Inject(method = "drawIndexedIndirect", at = @At("HEAD"))
    private void lucioraHarness$beforeIndirect(GpuBufferSlice commands, int count, CallbackInfo ci) {
        ConflictProbe.beforeTerrainIndirect((FrontendRenderPass) (Object) this, boundPipeline);
    }

    @Inject(method = "drawIndexedIndirect", at = @At("RETURN"))
    private void lucioraHarness$terrain(GpuBufferSlice commands, int count, CallbackInfo ci) {
        DrawAudit.terrainRecords(boundPipeline, count);
    }

    @Inject(method = {"draw", "drawIndirect", "drawIndexedIndirect"}, at = @At("RETURN"), require = 3)
    private void lucioraHarness$count(CallbackInfo ci) {
        DrawAudit.draw(boundPipeline, uniforms);
    }
}
