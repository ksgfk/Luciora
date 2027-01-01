package dev.luciora.client.mixin;

import com.llamalad7.mixinextras.injector.ModifyReturnValue;
import dev.luciora.client.LucioraClientMod;
import net.minecraft.client.Options;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(Options.class)
abstract class OptionsMixin {
    @ModifyReturnValue(method = "isRestartRequiredToApplyVideoSettings", at = @At("RETURN"))
    private boolean luciora$restartRequired(boolean original) {
        // The two vanilla presentation preferences are replaced by Luciora's backend selector.
        return LucioraClientMod.client().config().isRestartRequired();
    }
}
