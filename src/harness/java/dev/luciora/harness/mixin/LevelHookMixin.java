package dev.luciora.harness.mixin;

import net.minecraft.client.renderer.LevelRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(LevelRenderer.class)
abstract class LevelHookMixin {
    @Inject(method = "extractSectionDrawGroups", at = @At("HEAD"))
    private void lucioraHarness$conflict(CallbackInfoReturnable<Integer> ci) {
    }
}
