package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.blaze3d.systems.RenderSystem;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.diagnostics.LucioraDiagnostics;
import net.minecraft.client.OptionInstance;
import net.minecraft.client.Options;
import net.minecraft.client.gui.components.Tooltip;
import net.minecraft.client.renderer.state.OptionsRenderState;
import net.minecraft.network.chat.CommonComponents;
import net.minecraft.network.chat.Component;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Options.class)
abstract class OptionsMixin {
    @Shadow
    @Final
    private static Component TOOLTIP_NEEDS_RESTART;
    @Shadow
    @Final
    private static Component GRAPHICS_TOOLTIP_IMPROVED_TRANSPARENCY;

    @WrapOperation(method = "<init>", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/OptionInstance;createBoolean(Ljava/lang/String;Lnet/minecraft/client/OptionInstance$TooltipSupplier;ZLnet/minecraft/client/OptionInstance$ValueUpdateListener;)Lnet/minecraft/client/OptionInstance;"))
    private OptionInstance<Boolean> luciora$wrapImprovedTransparency(String key, OptionInstance.TooltipSupplier<Boolean> tooltip, boolean defaultValue, OptionInstance.ValueUpdateListener<Boolean> listener, Operation<OptionInstance<Boolean>> original) {
        if (!"options.improvedTransparency".equals(key)) {
            return original.call(key, tooltip, defaultValue, listener);
        }
        OptionInstance.TooltipSupplier<Boolean> restartAwareTooltip = value -> {
            if (RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device && value != device.lockedImprovedTransparency()) {
                return Tooltip.create(CommonComponents.joinLines(TOOLTIP_NEEDS_RESTART, CommonComponents.EMPTY, GRAPHICS_TOOLTIP_IMPROVED_TRANSPARENCY));
            }
            return tooltip.apply(value);
        };
        OptionInstance.ValueUpdateListener<Boolean> guarded = value -> {
            if (RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device) {
                if (value != device.lockedImprovedTransparency() && device.shouldWarnTransparencyChange()) {
                    LucioraDiagnostics.info("Improved Transparency is locked at startup (" + device.lockedImprovedTransparency() + "); restart required for changes to take effect");
                }
                return;
            }
            listener.valueChanged(value);
        };
        return original.call(key, restartAwareTooltip, defaultValue, guarded);
    }

    @Inject(method = "extractRenderState", at = @At("RETURN"))
    private void luciora$lockImprovedTransparency(OptionsRenderState state, CallbackInfo ci) {
        if (RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device) {
            boolean locked = device.lockedImprovedTransparency();
            if (state.improvedTransparency != locked) {
                if (device.shouldWarnTransparencyChange()) {
                    LucioraDiagnostics.info("Improved Transparency is locked at startup (" + locked + "); restart required for changes to take effect");
                }
                state.improvedTransparency = locked;
            }
        }
    }
}
