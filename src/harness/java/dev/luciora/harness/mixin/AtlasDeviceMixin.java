package dev.luciora.harness.mixin;

import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.frontend.FrontendGpuDevice;
import dev.luciora.harness.PbrAudit;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(FrontendGpuDevice.class)
abstract class AtlasDeviceMixin {
    @Inject(method = "createTexture(Ljava/lang/String;ILcom/mojang/renderpearl/api/GpuFormat;IIII)Lcom/mojang/renderpearl/api/textures/GpuTexture;",
            at = @At("RETURN"))
    private void lucioraHarness$created(String label, int usage, GpuFormat format, int w, int h, int layers, int mips,
                                        CallbackInfoReturnable<GpuTexture> result) {
        if ("Luciora NORMAL".equals(label) || "Luciora SPECULAR".equals(label)) {
            PbrAudit.created(result.getReturnValue(), "Luciora NORMAL".equals(label));
        }
    }
}
