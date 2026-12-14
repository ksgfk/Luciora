package dev.luciora.harness.mixin.validation;

import dev.luciora.harness.validation.VisualValidation;
import net.minecraft.client.Camera;
import net.minecraft.client.DeltaTracker;
import net.minecraft.client.renderer.extract.LevelExtractor;
import net.minecraft.client.renderer.state.level.PlayerRenderState;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(LevelExtractor.class)
abstract class VisualValidationHandsMixin {
    @Inject(method = "extractPlayerState", at = @At("TAIL"))
    private void lucioraHarness$holdPose(Camera camera, DeltaTracker delta, float partialTick, PlayerRenderState state, CallbackInfo ci) {
        VisualValidation.applyHandPose(state);
    }
}
