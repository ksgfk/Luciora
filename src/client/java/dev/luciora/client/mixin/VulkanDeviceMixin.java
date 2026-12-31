package dev.luciora.client.mixin;

import com.mojang.renderpearl.backend.vulkan.VulkanDevice;
import com.mojang.renderpearl.backend.vulkan.VulkanInstance;
import com.mojang.renderpearl.backend.vulkan.VulkanPhysicalDevice;
import com.mojang.renderpearl.backend.vulkan.checkpoints.CheckpointExtension;
import com.mojang.renderpearl.backend.vulkan.init.FeatureSet;
import dev.luciora.bridge.RuntimeLayouts;
import dev.luciora.client.LucioraClientMod;
import dev.luciora.client.reflex.VulkanReflex;
import org.lwjgl.vulkan.VkDevice;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.ModifyVariable;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(VulkanDevice.class)
abstract class VulkanDeviceMixin {
    @Unique private RuntimeLayouts.Device luciora$descriptor;

    @Inject(method = "<init>", at = @At(value = "INVOKE", target = "Lcom/mojang/renderpearl/backend/vulkan/VulkanPhysicalDevice;close()V"))
    private void luciora$capture(VulkanInstance instance, VulkanPhysicalDevice gpu, FeatureSet enabled, VkDevice device,
                                 long vma, CheckpointExtension checkpoint, CallbackInfo ci) {
        luciora$descriptor = VulkanReflex.describe((VulkanDevice) (Object) this, gpu, enabled,
                LucioraClientMod.client().reflexConfig().startupPcl());
    }

    @Inject(method = "<init>", at = @At("RETURN"))
    private void luciora$open(CallbackInfo ci) {
        LucioraClientMod.client().openDevice((VulkanDevice) (Object) this, luciora$descriptor);
        luciora$descriptor = null;
    }

    @ModifyVariable(method = "createSurface", at = @At("HEAD"), argsOnly = true, ordinal = 0)
    private boolean luciora$nativeSurface(boolean dxgi) {
        return false;
    }

    @Inject(method = "close", at = @At("HEAD"))
    private void luciora$close(CallbackInfo ci) {
        LucioraClientMod.client().closeDevice((VulkanDevice) (Object) this);
    }
}
