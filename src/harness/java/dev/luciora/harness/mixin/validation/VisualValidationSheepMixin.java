package dev.luciora.harness.mixin.validation;

import dev.luciora.harness.validation.VisualValidation;
import net.minecraft.client.model.animal.sheep.SheepModel;
import net.minecraft.client.renderer.entity.state.SheepRenderState;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(SheepModel.class)
abstract class VisualValidationSheepMixin {
    @Inject(method = "setupAnim(Lnet/minecraft/client/renderer/entity/state/SheepRenderState;)V", at = @At("HEAD"))
    private void lucioraHarness$nod(SheepRenderState state, CallbackInfo ci) {
        if (VisualValidation.articulateModels()) {
            state.headEatAngleScale = VisualValidation.alternatePose() ? .75f : 0;
            state.headEatPositionScale = VisualValidation.alternatePose() ? .52f : 0;
        }
    }
}
