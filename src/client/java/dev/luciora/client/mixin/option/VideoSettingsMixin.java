package dev.luciora.client.mixin.option;

import com.llamalad7.mixinextras.injector.ModifyReturnValue;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.serialization.Codec;
import dev.luciora.client.config.LucioraConfig;
import dev.luciora.client.config.LucioraConfig.PresentationLatency;
import dev.luciora.client.gui.HdrSettingsScreen;
import dev.luciora.client.gui.UrpSettingsScreen;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.io.IOException;
import java.util.Arrays;
import java.util.List;
import net.minecraft.client.Minecraft;
import net.minecraft.client.OptionInstance;
import net.minecraft.client.Options;
import net.minecraft.client.gui.components.Button;
import net.minecraft.client.gui.components.Tooltip;
import net.minecraft.client.gui.screens.AlertScreen;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.gui.screens.options.OptionsSubScreen;
import net.minecraft.client.gui.screens.options.VideoSettingsScreen;
import net.minecraft.network.chat.Component;
import org.slf4j.LoggerFactory;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(VideoSettingsScreen.class)
abstract class VideoSettingsMixin extends OptionsSubScreen {
    protected VideoSettingsMixin(Screen parent, Options options, Component title) {
        super(parent, options, title);
    }

    @Unique private Button luciora$hdrButton;
    @Unique private Button luciora$lightingButton;

    @Inject(method = "addOptions", at = @At("TAIL"))
    private void luciora$addPipelinePages(CallbackInfo ci) {
        if (RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device && list != null) {
            luciora$lightingButton = Button.builder(Component.translatable("luciora.urp.settings"), ignored -> minecraft.gui.setScreen(new UrpSettingsScreen(this, device))).build();
            list.addBig(luciora$lightingButton);
            luciora$hdrButton = Button.builder(Component.translatable("luciora.hdr.settings"), ignored -> minecraft.gui.setScreen(new HdrSettingsScreen(this, device))).build();
            list.addBig(luciora$hdrButton);
            luciora$refreshHdrButton(device);
        }
    }

    @Inject(method = "tick", at = @At("TAIL"))
    private void luciora$followPipeline(CallbackInfo ci) {
        if (luciora$hdrButton != null && RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device &&
            luciora$hdrButton.active != device.supportsHdrPipeline())
            luciora$refreshHdrButton(device);
    }

    @Unique
    private void luciora$refreshHdrButton(LucioraGpuDevice device) {
        luciora$lightingButton.active = device.supportsHdrPipeline();
        luciora$lightingButton.setTooltip(luciora$lightingButton.active ? null : Tooltip.create(Component.translatable("luciora.hdr.requiresUrp")));
        luciora$hdrButton.active = device.supportsHdrPipeline();
        luciora$hdrButton.setTooltip(luciora$hdrButton.active ? null : Tooltip.create(Component.translatable("luciora.hdr.requiresUrp")));
    }

    @ModifyReturnValue(method = "displayOptions", at = @At("RETURN"))
    private static OptionInstance<?>[] luciora$displayOptions(OptionInstance<?>[] original) {
        if (!(RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device))
            return original;
        var result = Arrays.copyOf(original, original.length + 2);
        result[original.length] = luciora$renderPipeline(device);
        result[original.length + 1] = luciora$presentationLatency(device);
        return result;
    }

    @Unique
    private static OptionInstance<String> luciora$renderPipeline(LucioraGpuDevice device) {
        String selected = device.preferredRenderPipeline();
        boolean forced = System.getProperty(LucioraConfig.PROPERTY_RENDER_PIPELINE) != null;
        var pipelines = forced ? List.of(selected) : List.of("luciora:vanilla", "luciora:urp");
        return new OptionInstance<>(
            "luciora.pipeline.title",
            OptionInstance.cachedConstantTooltip(Component.translatable(forced ? "luciora.pipeline.forced" : "luciora.pipeline.reload")),
            (caption, id) -> Component.literal(switch (id) {
                case "luciora:vanilla" -> "Vanilla";
                case "luciora:urp" -> "URP";
                default -> id;
            }),
            new OptionInstance.Enum<>(pipelines, Codec.STRING), selected, pipeline -> {
                try {
                    device.saveRenderPipeline(pipeline);
                } catch (IOException | IllegalArgumentException failure) {
                    LoggerFactory.getLogger("luciora").warn("Cannot save render pipeline {}", pipeline, failure);
                    var gui = Minecraft.getInstance().gui;
                    var parent = gui.screen();
                    gui.setScreen(new AlertScreen(() -> gui.setScreen(parent), Component.translatable("luciora.pipeline.title"), Component.translatable("luciora.pipeline.saveFailed")));
                }
            });
    }

    @Unique
    private static OptionInstance<PresentationLatency> luciora$presentationLatency(LucioraGpuDevice device) {
        boolean forced = System.getProperty(LucioraConfig.PROPERTY_PRESENTATION_LATENCY) != null;
        boolean reflex = device.supportsLowLatency();
        var modes = forced   ? List.of(device.presentationLatency())
                    : reflex ? List.of(PresentationLatency.AUTO, PresentationLatency.REFLEX, PresentationLatency.REFLEX_BOOST)
                             : List.of(PresentationLatency.AUTO, PresentationLatency.LOW);
        var initial = device.presentationLatency() == PresentationLatency.OFF && !forced ? PresentationLatency.AUTO : device.presentationLatency();
        return new OptionInstance<>(
            reflex ? "luciora.presentation.reflexTitle" : "luciora.presentation.latency",
            OptionInstance.cachedConstantTooltip(Component.translatable("luciora.presentation.tooltip")),
            (caption, mode) -> Component.translatable(reflex && mode == PresentationLatency.AUTO ? "luciora.presentation.reflex_off" : "luciora.presentation." + mode.id()), new OptionInstance.Enum<>(modes, Codec.STRING.xmap(PresentationLatency::parse, PresentationLatency::id)), initial, device::setPresentationLatency);
    }
}
