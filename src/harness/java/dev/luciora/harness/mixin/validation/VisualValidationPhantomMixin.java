package dev.luciora.harness.mixin.validation;

import dev.luciora.harness.validation.VisualValidation;
import net.minecraft.client.renderer.entity.PhantomRenderer;
import net.minecraft.client.renderer.entity.state.PhantomRenderState;
import net.minecraft.world.entity.monster.Phantom;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(PhantomRenderer.class)
abstract class VisualValidationPhantomMixin {
    @Inject(method = "extractRenderState(Lnet/minecraft/world/entity/monster/Phantom;Lnet/minecraft/client/renderer/entity/state/PhantomRenderState;F)V", at = @At("TAIL"))
    private void lucioraHarness$applyFlapTime(Phantom phantom, PhantomRenderState state, float partialTick, CallbackInfo ci) {
        state.flapTime = VisualValidation.phantomFlapTime(state.flapTime);
    }
}
