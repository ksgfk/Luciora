package dev.raynium.client.mixin.option;

import com.llamalad7.mixinextras.injector.ModifyReturnValue;
import dev.raynium.client.config.GraphicsApiSelection;
import net.minecraft.client.Options;
import net.minecraft.nbt.CompoundTag;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(Options.class)
abstract class UnavailableGraphicsApiMixin {
    @ModifyReturnValue(method = "dataFix", at = @At("RETURN"))
    private CompoundTag raynium$useVanillaDefault(CompoundTag options) {
        var saved = options.getString("preferredGraphicsBackend");
        if (saved.isPresent() && GraphicsApiSelection.decodeOption(saved.get()) != null)
            options.putString("preferredGraphicsBackend", "\"default\"");
        return options;
    }
}
