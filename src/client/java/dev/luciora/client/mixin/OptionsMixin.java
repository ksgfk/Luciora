package dev.luciora.client.mixin;

import com.llamalad7.mixinextras.injector.ModifyReturnValue;
import dev.luciora.client.LucioraClientMod;
import net.minecraft.client.Options;
import net.minecraft.util.Util;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(Options.class)
abstract class OptionsMixin {
    @ModifyReturnValue(method = "isRestartRequiredToApplyVideoSettings", at = @At("RETURN"))
    private boolean luciora$restartRequired(boolean original) {
        // In 26.4.1 the only vanilla checks are the two presentation settings owned by Luciora.
        return Util.getPlatform() == Util.OS.WINDOWS && LucioraClientMod.client().reflexConfig().isRestartRequired();
    }
}
