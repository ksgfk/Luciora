package dev.luciora.harness.mixin.validation;

import dev.luciora.harness.validation.VisualValidation;
import net.minecraft.client.particle.Particle;
import net.minecraft.client.particle.ParticleEngine;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(ParticleEngine.class)
abstract class VisualValidationParticlesMixin {
    @Inject(method = "tick", at = @At("HEAD"), cancellable = true)
    private void lucioraHarness$fixedTicks(CallbackInfo callback) {
        if (VisualValidation.controlsParticles() && !VisualValidation.buildingParticles())
            callback.cancel();
    }
    @Inject(method = "add", at = @At("HEAD"), cancellable = true)
    private void lucioraHarness$fixtureOnly(Particle particle, CallbackInfo callback) {
        if (VisualValidation.controlsParticles() && !VisualValidation.buildingParticles())
            callback.cancel();
    }
}
