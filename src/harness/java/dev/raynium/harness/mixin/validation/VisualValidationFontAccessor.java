package dev.raynium.harness.mixin.validation;

import net.minecraft.client.Minecraft;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Invoker;

@Mixin(Minecraft.class)
public interface VisualValidationFontAccessor {
    @Invoker("updateFontOptions")
    void rayniumHarness$resetFontAtlases();
}
