package dev.luciora.client.mixin;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.renderpearl.backend.vulkan.VulkanDevice;
import com.mojang.renderpearl.backend.vulkan.VulkanGpuSurface;
import dev.luciora.client.LucioraClientMod;
import dev.luciora.client.reflex.VulkanReflex;
import java.nio.LongBuffer;
import org.lwjgl.system.MemoryStack;
import org.lwjgl.vulkan.KHRSwapchain;
import org.lwjgl.vulkan.VK12;
import org.lwjgl.vulkan.VkAllocationCallbacks;
import org.lwjgl.vulkan.VkDevice;
import org.lwjgl.vulkan.VkSwapchainCreateInfoKHR;
import org.lwjgl.vulkan.VkSwapchainLatencyCreateInfoNV;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(VulkanGpuSurface.class)
abstract class VulkanGpuSurfaceMixin {
    @Shadow @Final private VulkanDevice device;
    @Shadow private long swapchain;
    @Unique private boolean luciora$latency;

    @WrapOperation(method = "configure", at = @At(value = "INVOKE", target = "Lorg/lwjgl/vulkan/KHRSwapchain;vkCreateSwapchainKHR(Lorg/lwjgl/vulkan/VkDevice;Lorg/lwjgl/vulkan/VkSwapchainCreateInfoKHR;Lorg/lwjgl/vulkan/VkAllocationCallbacks;Ljava/nio/LongBuffer;)I"))
    private int luciora$create(VkDevice vk, VkSwapchainCreateInfoKHR info, VkAllocationCallbacks callbacks,
                              LongBuffer output, Operation<Integer> original) {
        luciora$latency = false;
        var client = LucioraClientMod.client();
        if (client.owns(device) && client.reflex().canAttach()) {
            try (MemoryStack stack = MemoryStack.stackPush()) {
                if (VulkanReflex.optimized(device, info.surface(), info.presentMode(), stack)) {
                    long tail = info.pNext();
                    info.pNext(VkSwapchainLatencyCreateInfoNV.calloc(stack).sType$Default().latencyModeEnable(true));
                    int result;
                    try {
                        result = original.call(vk, info, callbacks, output);
                    } finally {
                        info.pNext(tail);
                    }
                    luciora$latency = result == VK12.VK_SUCCESS;
                    if (result != VK12.VK_ERROR_FEATURE_NOT_PRESENT && result != VK12.VK_ERROR_INITIALIZATION_FAILED
                            && result != VK12.VK_ERROR_EXTENSION_NOT_PRESENT) return result;
                }
            }
        }
        return original.call(vk, info, callbacks, output);
    }

    @Inject(method = "configure", at = @At("RETURN"))
    private void luciora$attach(CallbackInfo ci) {
        if (luciora$latency) LucioraClientMod.client().reflex().attach(swapchain);
    }

    @Inject(method = "destroySwapchain", at = @At(value = "INVOKE", target = "Lorg/lwjgl/vulkan/KHRSwapchain;vkDestroySwapchainKHR(Lorg/lwjgl/vulkan/VkDevice;JLorg/lwjgl/vulkan/VkAllocationCallbacks;)V"))
    private void luciora$detach(CallbackInfo ci) {
        if (luciora$latency) LucioraClientMod.client().reflex().detach(swapchain);
        luciora$latency = false;
    }

    @Inject(method = "present", at = @At(value = "INVOKE", target = "Lorg/lwjgl/vulkan/KHRSwapchain;vkQueuePresentKHR(Lorg/lwjgl/vulkan/VkQueue;Lorg/lwjgl/vulkan/VkPresentInfoKHR;)I"))
    private void luciora$presentStart(CallbackInfo ci) {
        if (luciora$latency) {
            var frames = LucioraClientMod.client().reflex().frames();
            if (frames != null) frames.beforePresent(swapchain);
        }
    }

    @ModifyExpressionValue(method = "present", at = @At(value = "INVOKE", target = "Lorg/lwjgl/vulkan/KHRSwapchain;vkQueuePresentKHR(Lorg/lwjgl/vulkan/VkQueue;Lorg/lwjgl/vulkan/VkPresentInfoKHR;)I"))
    private int luciora$presentEnd(int result) {
        if (luciora$latency) {
            var frames = LucioraClientMod.client().reflex().frames();
            if (frames != null) frames.afterPresent(swapchain, result == VK12.VK_SUCCESS || result == KHRSwapchain.VK_SUBOPTIMAL_KHR);
        }
        return result;
    }
}
