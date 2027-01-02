package dev.luciora.mixin;

import com.llamalad7.mixinextras.injector.ModifyReturnValue;
import dev.luciora.bootstrap.LucioraMod;
import dev.luciora.gui.LucioraVideoOptions;
import net.minecraft.client.Options;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(Options.class)
abstract class OptionsMixin {
    @ModifyReturnValue(method = "isRestartRequiredToApplyVideoSettings", at = @At("RETURN"))
    private boolean luciora$restartRequired(boolean original) {
        return LucioraVideoOptions.restartRequired(LucioraMod.config(), original);
    }
}
