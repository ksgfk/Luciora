package dev.luciora.client.mixin.backend;

import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.client.SceneResources;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(targets = {"com.mojang.renderpearl.backend.opengl.GlTexture", "com.mojang.renderpearl.backend.vulkan.VulkanGpuTexture"})
abstract class TextureMixin implements SceneResources.Tracked {
    @Unique
    private volatile long luciora$id;
    @Unique
    private long luciora$seenFrame;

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

    @Shadow(remap = false)
    private int views;

    @Inject(method = "<init>", at = @At("RETURN"))
    private void luciora$created(CallbackInfo ci) {
        SceneResources.created(this, false);
    }

    // OverlayTexture closes the owner immediately. Its sampled view still owns the backing image.
    @Inject(method = {"close", "removeViews"}, at = @At("RETURN"))
    private void luciora$retire(CallbackInfo ci) {
        if (views == 0 && ((GpuTexture) this).isClosed()) {
            SceneResources.closed(this);
        }
    }
}
