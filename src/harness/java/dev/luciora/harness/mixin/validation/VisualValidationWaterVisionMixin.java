package dev.luciora.harness.mixin.validation;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import dev.luciora.harness.validation.VisualValidation;
import net.minecraft.client.player.LocalPlayer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(LocalPlayer.class)
abstract class VisualValidationWaterVisionMixin {
    @ModifyExpressionValue(method = "getWaterVision", at = @At(value = "FIELD", target = "Lnet/minecraft/client/player/LocalPlayer;waterVisionTime:I"))
    private int lucioraHarness$waterVisionTicks(int original) {
        return VisualValidation.waterVisionTicks(original);
    }
}
