package dev.luciora.harness.mixin;

import dev.luciora.harness.HarnessMode;
import dev.luciora.harness.SodiumProbe;
import net.caffeinemc.mods.sodium.client.render.SodiumWorldRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(SodiumWorldRenderer.class)
abstract class SodiumSectionAuditMixin {
    @Inject(method = "prepareChunkRendering", at = @At("RETURN"), require = 1)
    private void lucioraHarness$inspect(CallbackInfo ci) {
        if (Boolean.getBoolean("luciora.harness.scene") && HarnessMode.NATIVE) {
            SodiumProbe.inspect();
        }
    }
}
