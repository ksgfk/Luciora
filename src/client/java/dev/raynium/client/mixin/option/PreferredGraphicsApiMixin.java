package dev.raynium.client.mixin.option;

import com.llamalad7.mixinextras.injector.ModifyReturnValue;
import dev.raynium.bridge.NativePlatform;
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
        var backends = NativePlatform.current().supportedBackends();
        var choices = Arrays.copyOf(original, original.length + backends.size());
        int ordinal = original.length;
        for (var backend : backends) {
            choices[ordinal] = raynium$newValue("RAYNIUM_" + backend.name(), ordinal, "raynium_" + backend.propertyValue(), "raynium.graphicsApi." + backend.propertyValue());
            ordinal++;
        }
        return choices;
    }
}
