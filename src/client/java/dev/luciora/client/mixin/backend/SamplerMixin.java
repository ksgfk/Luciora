package dev.luciora.client.mixin.backend;

import dev.luciora.client.SceneResources;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(targets = {"com.mojang.renderpearl.backend.opengl.GlSampler", "com.mojang.renderpearl.backend.vulkan.VulkanGpuSampler"})
abstract class SamplerMixin implements SceneResources.Sampler {
    @Unique
    private long luciora$samplerId;

    @Override
    public long luciora$samplerId() {
        if (luciora$samplerId == 0) {
            luciora$samplerId = SceneResources.nextSamplerId();
        }
        return luciora$samplerId;
    }

    @Inject(method = "close", at = @At("HEAD"))
    private void luciora$closed(CallbackInfo ci) {
        luciora$samplerId = 0;
    }
}
