package dev.luciora.client.mixin;

import com.llamalad7.mixinextras.sugar.Local;
import com.mojang.renderpearl.backend.vulkan.VulkanInstance;
import dev.luciora.client.reflex.VulkanReflex;
import java.util.Set;
import org.lwjgl.vulkan.KHRGetSurfaceCapabilities2;
import org.lwjgl.vulkan.VkInstanceCreateInfo;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(VulkanInstance.class)
abstract class VulkanInstanceMixin implements VulkanReflex.InstanceLayers {
    @Shadow @Final private Set<String> enabledExtensions;
    @Unique private boolean luciora$validation;

    @Override
    public boolean luciora$validationEnabled() { return luciora$validation; }

    @Inject(method = "<init>", at = @At(value = "INVOKE", target = "Lorg/lwjgl/vulkan/VK12;vkCreateInstance(Lorg/lwjgl/vulkan/VkInstanceCreateInfo;Lorg/lwjgl/vulkan/VkAllocationCallbacks;Lorg/lwjgl/PointerBuffer;)I"))
    private void luciora$captureLayers(CallbackInfo ci, @Local VkInstanceCreateInfo info) {
        var layers = info.ppEnabledLayerNames();
        if (layers == null) return;
        for (int i = 0; i < layers.remaining(); i++) {
            if ("VK_LAYER_KHRONOS_validation".equals(layers.getStringUTF8(i))) luciora$validation = true;
        }
    }

    @Inject(method = "getSupportedInstanceExtensions", at = @At("RETURN"))
    private void luciora$enableCapabilities(CallbackInfoReturnable<Set<String>> result) {
        String extension = KHRGetSurfaceCapabilities2.VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME;
        if (result.getReturnValue().contains(extension)) enabledExtensions.add(extension);
    }
}
