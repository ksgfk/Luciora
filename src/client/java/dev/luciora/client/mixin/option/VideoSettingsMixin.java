package dev.luciora.client.mixin.option;

import com.llamalad7.mixinextras.injector.ModifyReturnValue;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.serialization.Codec;
import dev.luciora.client.config.LucioraConfig;
import dev.luciora.client.config.LucioraConfig.PresentationLatency;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.util.Arrays;
import java.util.List;
import net.minecraft.client.OptionInstance;
import net.minecraft.client.gui.screens.options.VideoSettingsScreen;
import net.minecraft.network.chat.Component;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(VideoSettingsScreen.class)
abstract class VideoSettingsMixin {
    @ModifyReturnValue(method = "displayOptions", at = @At("RETURN"))
    private static OptionInstance<?>[] luciora$presentationLatency(OptionInstance<?>[] original) {
        if (!(RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device))
            return original;
        boolean forced = System.getProperty(LucioraConfig.PROPERTY_PRESENTATION_LATENCY) != null;
        boolean reflex = device.supportsLowLatency();
        var modes = forced ? List.of(device.presentationLatency())
                           : reflex ? List.of(PresentationLatency.AUTO, PresentationLatency.REFLEX, PresentationLatency.REFLEX_BOOST)
                                    : List.of(PresentationLatency.AUTO, PresentationLatency.LOW);
        var initial = device.presentationLatency() == PresentationLatency.OFF && !forced ? PresentationLatency.AUTO : device.presentationLatency();
        var option = new OptionInstance<>(
            reflex ? "luciora.presentation.reflexTitle" : "luciora.presentation.latency",
            OptionInstance.cachedConstantTooltip(Component.translatable("luciora.presentation.tooltip")),
            (caption, mode) -> Component.translatable(reflex && mode == PresentationLatency.AUTO
                ? "luciora.presentation.reflex_off" : "luciora.presentation." + mode.id()),
            new OptionInstance.Enum<>(modes, Codec.STRING.xmap(PresentationLatency::parse, PresentationLatency::id)),
            initial, device::setPresentationLatency);
        var result = Arrays.copyOf(original, original.length + 1);
        result[original.length] = option;
        return result;
    }
}
