package dev.luciora.client.mixin.backend;

import dev.luciora.client.SceneResources;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(targets = {
        "com.mojang.renderpearl.backend.opengl.GlTransientMemory$TransientGpuBuffer",
        "com.mojang.renderpearl.backend.vulkan.VulkanTransientMemory$TransientGpuBuffer"
})
abstract class TransientBufferMixin implements SceneResources.Tracked {
    @Unique private volatile long luciora$id;
    @Unique private long luciora$seenFrame;

    @Override
    public long luciora$id() {
        return luciora$id;
    }

    @Override
    public void luciora$id(long id) {
        luciora$id = id;
    }

    @Override
    public long luciora$seenFrame() {
        return luciora$seenFrame;
    }

    @Override
    public void luciora$seenFrame(long frame) {
        luciora$seenFrame = frame;
    }

    @Inject(method = "<init>", at = @At("RETURN"))
    private void luciora$created(CallbackInfo ci) {
        SceneResources.created(this, true);
    }

    @Inject(method = "close", at = @At("HEAD"))
    private void luciora$closed(CallbackInfo ci) {
        SceneResources.closed(this);
    }
}
