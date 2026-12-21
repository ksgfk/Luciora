package dev.luciora.client.mixin.backend;

import dev.luciora.client.world.DrawCapture;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(targets = {"com.mojang.renderpearl.backend.opengl.GlSampler", "com.mojang.renderpearl.backend.vulkan.VulkanGpuSampler"})
abstract class SamplerMixin {
    @Inject(method = "close", at = @At("HEAD"))
    private void luciora$closed(CallbackInfo ci) {
        DrawCapture.samplerClosed(this);
    }
}
