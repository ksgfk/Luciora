package dev.luciora.client.mixin.backend;

import java.nio.ByteBuffer;
import java.nio.IntBuffer;
import java.util.Arrays;
import java.util.HashMap;

import com.llamalad7.mixinextras.sugar.Local;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.pipeline.IndexType;
import com.mojang.renderpearl.frontend.FrontendRenderPass;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import dev.luciora.client.world.DrawCapture;
import org.lwjgl.PointerBuffer;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(FrontendRenderPass.class)
abstract class RenderPassMixin {
    @Shadow public FrontendRenderPipeline boundPipeline;
    @Shadow @Final public GpuBufferSlice[] vertexBuffers;
    @Shadow protected GpuBuffer indexBuffer;
    @Shadow @Final protected HashMap<String, Object> uniforms;
    @Shadow @Final private RenderPass.RenderArea renderArea;
    @Unique private int luciora$stride;
    @Unique private int[] luciora$rect;
    @Unique private byte[] luciora$constants;

    @Unique
    private int[] luciora$rectangles() {
        if (luciora$rect == null) {
            luciora$rect = new int[]{renderArea.x(), renderArea.y(), renderArea.width(), renderArea.height(), 0, 0, 0, 0};
        }
        return luciora$rect;
    }

    @Inject(method = "setIndexBuffer", at = @At("RETURN"))
    private void luciora$index(GpuBuffer buffer, IndexType type, CallbackInfo ci) {
        luciora$stride = type.bytes;
    }

    @Inject(method = "setPipeline", at = @At("RETURN"))
    private void luciora$pipeline(CallbackInfo ci) {
        luciora$constants = null;
    }

    @Inject(method = "pushConstants", at = @At("HEAD"))
    private void luciora$push(ByteBuffer data, CallbackInfo ci) {
        if (DrawCapture.active()) {
            luciora$constants = new byte[boundPipeline.pushConstantSize()];
            data.get(data.position(), luciora$constants);
        }
    }

    @Inject(method = "setViewport", at = @At("RETURN"))
    private void luciora$viewport(int x, int y, int width, int height, CallbackInfo ci) {
        luciora$rectangles()[0] = x;
        luciora$rect[1] = y;
        luciora$rect[2] = width;
        luciora$rect[3] = height;
    }

    @Inject(method = "enableScissor", at = @At("RETURN"))
    private void luciora$scissor(int x, int y, int width, int height, CallbackInfo ci) {
        luciora$rectangles()[4] = x;
        luciora$rect[5] = y;
        luciora$rect[6] = width;
        luciora$rect[7] = height;
    }

    @Inject(method = "disableScissor", at = @At("RETURN"))
    private void luciora$disable(CallbackInfo ci) {
        if (luciora$rect != null) {
            Arrays.fill(luciora$rect, 4, 8, 0);
        }
    }

    @Unique
    private void luciora$draw(boolean indexed, int count, int instances, int first, int base, int firstInstance,
                              int draws, GpuBufferSlice indirect) {
        if (DrawCapture.active()) {
            DrawCapture.observe(boundPipeline, uniforms, vertexBuffers, indexBuffer, luciora$stride, renderArea, luciora$rect,
                    luciora$constants, indexed, count, instances, first, base, firstInstance, draws, indirect);
        }
    }

    @Inject(method = "draw", at = @At(value = "INVOKE",
            target = "Lcom/mojang/renderpearl/backend/api/RenderPassBackend;draw(IIII)V"))
    private void luciora$direct(int count, int instances, int first, int firstInstance, CallbackInfo ci) {
        luciora$draw(false, count, instances, first, 0, firstInstance, 1, null);
    }

    @Inject(method = "drawIndexed", at = @At(value = "INVOKE",
            target = "Lcom/mojang/renderpearl/backend/api/RenderPassBackend;drawIndexed(IIIII)V"))
    private void luciora$indexed(int count, int instances, int first, int base, int firstInstance, CallbackInfo ci) {
        luciora$draw(true, count, instances, first, base, firstInstance, 1, null);
    }

    // Observe each command after its per-draw uniform uploader has run.
    @Inject(method = "drawMultipleIndexed", at = @At(value = "INVOKE",
            target = "Lcom/mojang/renderpearl/backend/api/RenderPassBackend;drawIndexed(IIIII)V"))
    private void luciora$multiple(CallbackInfo ci, @Local RenderPass.Draw<?> draw) {
        luciora$draw(true, draw.indexCount(), 1, draw.firstIndex(), draw.baseVertex(), 0, 1, null);
    }

    @Inject(method = "drawIndexedIndirect", at = @At(value = "INVOKE",
            target = "Lcom/mojang/renderpearl/backend/api/RenderPassBackend;drawIndexedIndirect(Lcom/mojang/renderpearl/api/buffers/GpuBufferSlice;I)V"))
    private void luciora$indexedIndirect(GpuBufferSlice commands, int count, CallbackInfo ci) {
        luciora$draw(true, 0, 0, 0, 0, 0, count, commands);
    }

    @Inject(method = "drawIndirect", at = @At(value = "INVOKE",
            target = "Lcom/mojang/renderpearl/backend/api/RenderPassBackend;drawIndirect(Lcom/mojang/renderpearl/api/buffers/GpuBufferSlice;I)V"))
    private void luciora$indirect(GpuBufferSlice commands, int count, CallbackInfo ci) {
        luciora$draw(false, 0, 0, 0, 0, 0, count, commands);
    }

    @Inject(method = "multiDrawIndexed(Ljava/nio/IntBuffer;III)V", at = @At("HEAD"))
    private void luciora$indexedBatch(IntBuffer args, int instances, int firstInstance, int draws, CallbackInfo ci) {
        for (int i = 0; i < draws && DrawCapture.active(); i++) {
            int p = args.position() + i * 3;
            luciora$draw(true, args.get(p + 1), instances, args.get(p), args.get(p + 2), firstInstance, 1, null);
        }
    }

    @Inject(method = "multiDrawIndexed(Lorg/lwjgl/PointerBuffer;Ljava/nio/IntBuffer;Ljava/nio/IntBuffer;I)V", at = @At("HEAD"))
    private void luciora$indexedArrays(PointerBuffer offsets, IntBuffer counts, IntBuffer bases, int draws, CallbackInfo ci) {
        for (int i = 0; i < draws && DrawCapture.active(); i++) {
            int first = Math.toIntExact(offsets.get(offsets.position() + i) / luciora$stride);
            luciora$draw(true, counts.get(counts.position() + i), 1, first, bases.get(bases.position() + i), 0, 1, null);
        }
    }

    @Inject(method = "multiDraw(Ljava/nio/IntBuffer;III)V", at = @At("HEAD"))
    private void luciora$batch(IntBuffer args, int instances, int firstInstance, int draws, CallbackInfo ci) {
        for (int i = 0; i < draws && DrawCapture.active(); i++) {
            int p = args.position() + i * 2;
            luciora$draw(false, args.get(p + 1), instances, args.get(p), 0, firstInstance, 1, null);
        }
    }

    @Inject(method = "multiDraw(Ljava/nio/IntBuffer;Ljava/nio/IntBuffer;I)V", at = @At("HEAD"))
    private void luciora$arrays(IntBuffer first, IntBuffer counts, int draws, CallbackInfo ci) {
        for (int i = 0; i < draws && DrawCapture.active(); i++) {
            luciora$draw(false, counts.get(counts.position() + i), 1, first.get(first.position() + i), 0, 0, 1, null);
        }
    }
}
