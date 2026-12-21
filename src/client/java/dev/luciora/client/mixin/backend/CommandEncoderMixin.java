package dev.luciora.client.mixin.backend;

import java.nio.ByteBuffer;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.client.SceneResources;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(targets = {
        "com.mojang.renderpearl.backend.opengl.GlCommandEncoder",
        "com.mojang.renderpearl.backend.vulkan.VulkanCommandEncoder"
})
abstract class CommandEncoderMixin {
    @Inject(method = "writeToBuffer", at = @At("HEAD"))
    private void luciora$write(GpuBufferSlice target, ByteBuffer data, CallbackInfo ci) {
        if (SceneResources.VERIFY) {
            SceneResources.GUARD.write(target.buffer(), target.offset(), data.remaining());
        }
    }

    @Inject(method = "copyToBuffer", at = @At("HEAD"))
    private void luciora$copy(GpuBufferSlice source, GpuBufferSlice target, CallbackInfo ci) {
        if (SceneResources.VERIFY) {
            SceneResources.GUARD.write(target.buffer(), target.offset(), source.length());
        }
    }

    @Inject(method = "copyTextureToBuffer", at = @At("HEAD"))
    private void luciora$texture(GpuTexture source, GpuBuffer target, long offset, int mip, int x, int y,
                                 int width, int height, CallbackInfo ci) {
        if (SceneResources.VERIFY) {
            SceneResources.GUARD.write(target, offset, (long) width * height * source.getFormat().blockSize());
        }
    }

    @Inject(method = "submit", at = @At("RETURN"))
    private void luciora$retire(CallbackInfo ci) {
        SceneResources.retireTransient();
    }
}
