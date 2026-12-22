package dev.luciora.harness.mixin;

import com.llamalad7.mixinextras.sugar.Local;
import dev.luciora.harness.ConflictProbe;
import net.minecraft.client.gui.Gui;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Gui.class)
abstract class GuiAuditMixin {
    @Inject(method = "extractRenderState", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/gui/GuiGraphicsExtractor;applyCursor(Lcom/mojang/blaze3d/platform/Window;)V"))
    private void lucioraHarness$invert(CallbackInfo ci, @Local GuiGraphicsExtractor graphics) {
        ConflictProbe.overlay(graphics);
    }
}
