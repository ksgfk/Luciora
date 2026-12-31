package dev.luciora.client.mixin;

import com.llamalad7.mixinextras.sugar.Local;
import dev.luciora.client.LucioraClientMod;
import dev.luciora.client.debug.ReflexDebugEntry;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.Gui;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Gui.class)
abstract class GuiMixin {
    @Unique private final ReflexDebugEntry luciora$overlay = new ReflexDebugEntry();

    @Inject(method = "extractRenderState", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/gui/GuiGraphicsExtractor;applyCursor(Lcom/mojang/blaze3d/platform/Window;)V"))
    private void luciora$extract(CallbackInfo ci, @Local GuiGraphicsExtractor graphics) {
        luciora$overlay.draw(Minecraft.getInstance(), graphics, LucioraClientMod.client().reflex());
    }
}
