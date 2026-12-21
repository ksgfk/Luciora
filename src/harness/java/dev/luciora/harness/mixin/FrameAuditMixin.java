package dev.luciora.harness.mixin;

import dev.luciora.harness.DrawAudit;
import dev.luciora.harness.ProbeStats;
import net.minecraft.client.renderer.GameRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(GameRenderer.class)
abstract class FrameAuditMixin {
    @Inject(method = "render3dHud", at = @At("HEAD"), require = 1)
    private void lucioraHarness$hand(CallbackInfo ci) {
        DrawAudit.hand();
    }

    @Inject(method = "render", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/renderer/GameRenderer;renderLevel()V", shift = At.Shift.AFTER), require = 1)
    private void lucioraHarness$verify(CallbackInfo ci) {
        if (Boolean.getBoolean("luciora.harness.scene") && System.getProperty("luciora.native.dir") != null) {
            ProbeStats.verify();
        }
    }
}
