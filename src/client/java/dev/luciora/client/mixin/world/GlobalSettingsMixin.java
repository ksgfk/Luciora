package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.sugar.Local;
import dev.luciora.client.world.DrawCapture;
import net.minecraft.client.renderer.GlobalSettingsUniform;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(GlobalSettingsUniform.class)
abstract class GlobalSettingsMixin {
    @Inject(method = "update", at = @At("HEAD"))
    private void luciora$glint(CallbackInfo ci, @Local(argsOnly = true) double alpha) {
        DrawCapture.glintAlpha((float) alpha);
    }
}
