package dev.raynium.client.mixin.option;

import com.llamalad7.mixinextras.injector.ModifyReturnValue;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.serialization.Codec;
import dev.raynium.client.config.RayniumConfig;
import dev.raynium.client.config.RayniumConfig.PresentationLatency;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import java.util.Arrays;
import java.util.List;
import net.minecraft.client.OptionInstance;
import net.minecraft.client.Options;
import net.minecraft.client.gui.screens.options.VideoSettingsScreen;
import net.minecraft.network.chat.Component;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(VideoSettingsScreen.class)
abstract class VideoSettingsMixin {
    @ModifyReturnValue(method = "displayOptions", at = @At("RETURN"))
    private static OptionInstance<?>[] raynium$presentationLatency(OptionInstance<?>[] original) {
        if (!(RenderSystem.tryGetDevice() instanceof RayniumGpuDevice device))
            return original;
        boolean forced = System.getProperty(RayniumConfig.PROPERTY_PRESENTATION_LATENCY) != null;
        boolean reflex = device.supportsLowLatency();
        var modes = forced ? List.of(device.presentationLatency())
                           : reflex ? List.of(PresentationLatency.AUTO, PresentationLatency.REFLEX, PresentationLatency.REFLEX_BOOST)
                                    : List.of(PresentationLatency.AUTO, PresentationLatency.LOW);
        var initial = device.presentationLatency() == PresentationLatency.OFF && !forced ? PresentationLatency.AUTO : device.presentationLatency();
        var option = new OptionInstance<>(reflex ? "raynium.presentation.reflexTitle" : "raynium.presentation.latency",
                                          OptionInstance.cachedConstantTooltip(Component.translatable("raynium.presentation.tooltip")),
                                          (caption, mode) -> Options.genericValueLabel(caption, Component.translatable("raynium.presentation." + mode.id())), new OptionInstance.Enum<>(modes, Codec.STRING.xmap(PresentationLatency::parse, PresentationLatency::id)), initial, device::setPresentationLatency);
        var result = Arrays.copyOf(original, original.length + 1);
        result[original.length] = option;
        return result;
    }
}
