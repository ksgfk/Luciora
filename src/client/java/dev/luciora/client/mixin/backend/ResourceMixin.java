package dev.luciora.client.mixin.backend;

import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import dev.luciora.client.SceneResources;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(targets = {
        "com.mojang.renderpearl.backend.opengl.GlBuffer$Direct",
        "com.mojang.renderpearl.backend.vulkan.VulkanGpuBuffer$Direct"
})
abstract class ResourceMixin implements SceneResources.Tracked {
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
        SceneResources.created(this, false);
    }

    @Inject(method = "map", at = @At("RETURN"))
    private void luciora$map(long offset, long size, boolean read, boolean write,
                              CallbackInfoReturnable<GpuBufferSlice.MappedView> result) {
        if (SceneResources.VERIFY && write) {
            SceneResources.GUARD.write(this, offset, size);
        }
    }

    @Inject(method = "close", at = @At("HEAD"))
    private void luciora$closed(CallbackInfo ci) {
        SceneResources.closed(this);
    }
}
