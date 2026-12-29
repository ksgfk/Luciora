package dev.luciora.client.mixin.option;

import com.llamalad7.mixinextras.injector.ModifyReturnValue;
import dev.luciora.bridge.NativePlatform;
import dev.luciora.client.rhi.NativeEnvironment;

import java.util.Arrays;

import net.minecraft.client.PreferredGraphicsApi;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Invoker;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(PreferredGraphicsApi.class)
abstract class PreferredGraphicsApiMixin {
    @Invoker("<init>")
    private static PreferredGraphicsApi luciora$newValue(String name, int ordinal, String id, String translationKey) {
        throw new AssertionError();
    }

    @ModifyReturnValue(method = "$values", at = @At("RETURN"))
    private static PreferredGraphicsApi[] luciora$addChoices(PreferredGraphicsApi[] original) {
        var backends = NativeEnvironment.Backend.supported(NativePlatform.current());
        var choices = Arrays.copyOf(original, original.length + backends.size());
        int ordinal = original.length;
        for (var backend : backends) {
            choices[ordinal] = luciora$newValue(
                "LUCIORA_" + backend.name(),
                ordinal,
                "luciora_" + backend.propertyValue(),
                "luciora.graphicsApi." + backend.propertyValue());
            ordinal++;
        }
        return choices;
    }
}
