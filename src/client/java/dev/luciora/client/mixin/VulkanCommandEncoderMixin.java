package dev.luciora.client.mixin;

import com.mojang.renderpearl.backend.vulkan.VulkanCommandEncoder;
import dev.luciora.client.LucioraClientMod;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(VulkanCommandEncoder.class)
abstract class VulkanCommandEncoderMixin {
    @Inject(method = "submit", at = @At(value = "INVOKE", target = "Lcom/mojang/renderpearl/backend/vulkan/VulkanQueue$Submission;close()V", shift = At.Shift.AFTER))
    private void luciora$submitted(CallbackInfo ci) {
        var frames = LucioraClientMod.client().reflex().frames();
        if (frames != null) frames.submitted();
    }
}
