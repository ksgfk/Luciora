package dev.luciora.harness.mixin.validation;

import dev.luciora.harness.validation.VisualValidation;
import net.minecraft.client.renderer.entity.GuardianRenderer;
import net.minecraft.client.renderer.entity.state.GuardianRenderState;
import net.minecraft.world.entity.monster.Guardian;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(GuardianRenderer.class)
abstract class VisualValidationGuardianMixin {
    @Inject(method = "extractRenderState(Lnet/minecraft/world/entity/monster/Guardian;Lnet/minecraft/client/renderer/entity/state/GuardianRenderState;F)V", at = @At("TAIL"))
    private void lucioraHarness$applyPose(Guardian guardian, GuardianRenderState state, float partialTick, CallbackInfo ci) {
        VisualValidation.applyGuardianPose(state);
    }
}
