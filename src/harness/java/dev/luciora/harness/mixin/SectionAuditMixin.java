package dev.luciora.harness.mixin;

import dev.luciora.harness.HarnessMode;
import dev.luciora.harness.ProbeStats;
import net.minecraft.client.renderer.LevelRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(LevelRenderer.class)
abstract class SectionAuditMixin {
    @Inject(method = "extractSectionDrawGroups", at = @At(value = "FIELD", ordinal = 0,
            target = "Lnet/minecraft/client/renderer/LevelRenderer;visibleSections:Lit/unimi/dsi/fastutil/objects/ObjectArrayList;"), require = 1)
    private void lucioraHarness$inspect(CallbackInfoReturnable<Integer> ci) {
        if (Boolean.getBoolean("luciora.harness.scene") && HarnessMode.NATIVE) {
            ProbeStats.inspect((LevelRenderer) (Object) this);
        }
    }
}
