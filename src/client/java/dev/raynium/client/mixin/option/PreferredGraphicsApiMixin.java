package dev.raynium.client.mixin.option;

import com.llamalad7.mixinextras.injector.ModifyReturnValue;
import java.util.Arrays;
import net.minecraft.client.PreferredGraphicsApi;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Invoker;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(PreferredGraphicsApi.class)
abstract class PreferredGraphicsApiMixin {
    @Invoker("<init>")
    private static PreferredGraphicsApi raynium$newValue(String name, int ordinal, String id, String translationKey) {
        throw new AssertionError();
    }

    @ModifyReturnValue(method = "$values", at = @At("RETURN"))
    private static PreferredGraphicsApi[] raynium$addChoices(PreferredGraphicsApi[] original) {
        var choices = Arrays.copyOf(original, original.length + 2);
        choices[original.length] = raynium$newValue("RAYNIUM_D3D12", original.length, "raynium_d3d12", "raynium.graphicsApi.d3d12");
        choices[original.length + 1] = raynium$newValue("RAYNIUM_VULKAN", original.length + 1, "raynium_vulkan", "raynium.graphicsApi.vulkan");
        return choices;
    }
}
