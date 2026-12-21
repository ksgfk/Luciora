package dev.luciora.harness.mixin;

import java.nio.ByteBuffer;

import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.frontend.FrontendCommandEncoder;
import dev.luciora.harness.PbrAudit;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(FrontendCommandEncoder.class)
abstract class AtlasUploadMixin {
    @Inject(method = "writeToTexture", at = @At("HEAD"))
    private void lucioraHarness$upload(GpuTexture texture, ByteBuffer data, int level, int layer,
                                       int x, int y, int w, int h, CallbackInfo ci) {
        PbrAudit.write(texture, data, level, x, y, w, h);
    }
}
