package dev.luciora.harness.mixin.validation;

import dev.luciora.harness.validation.VisualValidation;
import net.minecraft.client.model.object.chest.ChestModel;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.ModifyVariable;

@Mixin(ChestModel.class)
abstract class VisualValidationChestMixin {
    @ModifyVariable(method = "setupAnim(Ljava/lang/Float;)V", at = @At("HEAD"), argsOnly = true, ordinal = 0)
    private Float lucioraHarness$openLid(Float open) {
        return VisualValidation.alternatePose() ? .34f : open;
    }
}
