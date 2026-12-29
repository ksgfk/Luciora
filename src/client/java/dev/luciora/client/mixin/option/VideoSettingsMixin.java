package dev.luciora.client.mixin.option;

import com.google.gson.JsonParseException;
import com.llamalad7.mixinextras.injector.ModifyReturnValue;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.serialization.Codec;
import dev.luciora.client.config.LucioraConfig;
import dev.luciora.client.config.LucioraConfig.PresentationLatency;
import dev.luciora.client.config.TitanConfig;
import dev.luciora.client.gui.TitanSettingsScreen;
import dev.luciora.client.renderpearl.LucioraGpuDevice;

import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashSet;
import java.util.List;

import net.minecraft.client.Minecraft;
import net.minecraft.client.OptionInstance;
import net.minecraft.client.Options;
import net.minecraft.client.TextureFilteringMethod;
import net.minecraft.client.gui.components.Button;
import net.minecraft.client.gui.components.Tooltip;
import net.minecraft.client.gui.screens.AlertScreen;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.gui.screens.options.OptionsSubScreen;
import net.minecraft.client.gui.screens.options.VideoSettingsScreen;
import net.minecraft.network.chat.CommonComponents;
import net.minecraft.network.chat.Component;
import org.slf4j.LoggerFactory;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(VideoSettingsScreen.class)
abstract class VideoSettingsMixin extends OptionsSubScreen {
    @Shadow
    @Final
    private int oldMipmaps;
    @Shadow
    @Final
    private int oldAnisotropyBit;
    @Shadow
    @Final
    private TextureFilteringMethod oldTextureFiltering;

    @Unique
    private String luciora$oldPbrFormat;
    @Unique
    private String luciora$oldMaterialLut;

    protected VideoSettingsMixin(Screen parent, Options options, Component title) {
        super(parent, options, title);
    }

    @ModifyReturnValue(method = "displayOptions", at = @At("RETURN"))
    private static OptionInstance<?>[] luciora$displayOptions(OptionInstance<?>[] original) {
        if (!(RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device)) {
            return original;
        }
        var result = Arrays.copyOf(original, original.length + 2);
        result[original.length] = luciora$presentationLatency(device);
        result[original.length + 1] = luciora$backBufferCount(device);
        return result;
    }

    @Inject(method = "addOptions", at = @At("TAIL"))
    private void luciora$addLucioraOptions(CallbackInfo ci) {
        if (!(RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device) || list == null) {
            return;
        }
        if (luciora$oldPbrFormat == null) {
            luciora$oldPbrFormat = LucioraConfig.livePbrFormat();
            luciora$oldMaterialLut = LucioraConfig.liveMaterialLut();
        }
        list.addHeader(Component.translatable("luciora.options.header"));

        var pipelineOption = luciora$renderPipeline(device);
        boolean titanActive = TitanConfig.PIPELINE_ID.equals(device.worldPipeline());
        var titanButton = Button.builder(
            Component.translatable("luciora.titan.settings"),
            ignored -> minecraft.gui.setScreen(new TitanSettingsScreen(this, device))).build();
        titanButton.active = titanActive;
        if (!titanActive) {
            titanButton.setTooltip(Tooltip.create(Component.translatable("luciora.titan.requiresTitan")));
        }
        list.addSmall(pipelineOption.createButton(options), titanButton);
        list.addSmall(luciora$pbrFormat(device), luciora$materialLut(device));
    }

    @Inject(method = "removed", at = @At("HEAD"))
    private void luciora$reloadTexturesOnMaterialChange(CallbackInfo ci) {
        if (!(RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device) || luciora$oldPbrFormat == null) {
            return;
        }
        String currentPbr = LucioraConfig.livePbrFormat();
        String currentLut = LucioraConfig.liveMaterialLut();
        var profile = device.extractionProfile();
        boolean pbrChanged = profile.pbrAtlases() && !currentPbr.equals(luciora$oldPbrFormat);
        boolean lutChanged = profile.materialLut() && !currentLut.equals(luciora$oldMaterialLut);
        luciora$oldPbrFormat = currentPbr;
        luciora$oldMaterialLut = currentLut;
        if (!pbrChanged && !lutChanged) {
            return;
        }
        boolean vanillaWillReload = options.mipmapLevels().get() != oldMipmaps
            || options.maxAnisotropyBit().get() != oldAnisotropyBit
            || options.textureFiltering().get() != oldTextureFiltering;
        if (!vanillaWillReload) {
            minecraft.delayTextureReload();
        }
    }

    @Unique
    private static OptionInstance<PresentationLatency> luciora$presentationLatency(LucioraGpuDevice device) {
        boolean forced = System.getProperty(LucioraConfig.PROPERTY_PRESENTATION_LATENCY) != null;
        boolean reflex = device.supportsLowLatency();
        var modes = forced
            ? List.of(device.presentationLatency())
            : reflex
                ? List.of(PresentationLatency.AUTO, PresentationLatency.REFLEX, PresentationLatency.REFLEX_BOOST)
                : List.of(PresentationLatency.AUTO, PresentationLatency.LOW);
        var initial = device.presentationLatency() == PresentationLatency.OFF && !forced
            ? PresentationLatency.AUTO
            : device.presentationLatency();
        return new OptionInstance<>(
            reflex ? "luciora.presentation.reflexTitle" : "luciora.presentation.latency",
            OptionInstance.cachedConstantTooltip(Component.translatable(forced ? "luciora.options.forced" : "luciora.presentation.tooltip")),
            (caption, mode) -> Component.translatable(reflex && mode == PresentationLatency.AUTO
                ? "luciora.presentation.reflex_off"
                : "luciora.presentation." + mode.id()),
            new OptionInstance.Enum<>(modes, Codec.STRING.xmap(PresentationLatency::parse, PresentationLatency::id)),
            initial,
            device::setPresentationLatency);
    }

    @Unique
    private static OptionInstance<Integer> luciora$backBufferCount(LucioraGpuDevice device) {
        boolean forced = System.getProperty(LucioraConfig.PROPERTY_BACK_BUFFER_COUNT) != null;
        int initial = device.backBufferCount();
        var choices = forced ? List.of(initial) : List.of(0, 2, 3);
        return new OptionInstance<>(
            "luciora.presentation.backBufferCount",
            OptionInstance.cachedConstantTooltip(Component.translatable(forced ? "luciora.options.forced" : "luciora.presentation.backBufferCount.tooltip")),
            (caption, count) -> count == 0
                ? Component.translatable("luciora.presentation.backBufferCount.auto")
                : Component.literal(Integer.toString(count)),
            new OptionInstance.Enum<>(choices, Codec.INT),
            initial,
            device::setBackBufferCount);
    }

    @Unique
    private static final String PASSTHROUGH_PIPELINE = "luciora:passthrough";

    @Unique
    private static OptionInstance<String> luciora$renderPipeline(LucioraGpuDevice device) {
        String selected = device.savedWorldPipeline();
        String startup = LucioraConfig.current().worldPipeline();
        boolean forced = System.getProperty(LucioraConfig.PROPERTY_WORLD_PIPELINE) != null;
        List<String> pipelines;
        if (forced) {
            pipelines = List.of(device.worldPipeline());
            selected = device.worldPipeline();
        } else {
            var registered = new LinkedHashSet<String>();
            for (var entry : device.registeredWorldPipelines()) {
                registered.add(entry.id());
            }
            var ordered = new LinkedHashSet<String>();
            ordered.add(LucioraConfig.DEFAULT_WORLD_PIPELINE);
            if (registered.contains(TitanConfig.PIPELINE_ID)) {
                ordered.add(TitanConfig.PIPELINE_ID);
            }
            for (String id : registered) {
                if (!PASSTHROUGH_PIPELINE.equals(id)) {
                    ordered.add(id);
                }
            }
            ordered.add(selected);
            pipelines = new ArrayList<>(ordered);
        }
        return new OptionInstance<>(
            "luciora.pipeline.title",
            value -> {
                if (forced) {
                    return Tooltip.create(Component.translatable("luciora.pipeline.forced"));
                }
                if (!value.equals(startup)) {
                    return Tooltip.create(CommonComponents.joinLines(
                        Component.translatable("options.needsRestart"),
                        CommonComponents.EMPTY,
                        Component.translatable("luciora.pipeline.tooltip")));
                }
                return Tooltip.create(Component.translatable("luciora.pipeline.tooltip"));
            },
            (caption, id) -> luciora$pipelineLabel(id),
            new OptionInstance.Enum<>(pipelines, Codec.STRING),
            selected,
            pipeline -> {
                try {
                    device.saveWorldPipeline(pipeline);
                } catch (IOException | JsonParseException | IllegalArgumentException failure) {
                    LoggerFactory.getLogger("luciora").warn("Cannot save world pipeline {}", pipeline, failure);
                    luciora$showSaveAlert("luciora.pipeline.title", "luciora.pipeline.saveFailed");
                }
            });
    }

    @Unique
    private static Component luciora$pipelineLabel(String id) {
        return switch (id) {
            case "luciora:vanilla" -> Component.translatable("luciora.pipeline.vanilla");
            case "luciora:titan" -> Component.translatable("luciora.pipeline.titan");
            case "luciora:passthrough" -> Component.translatable("luciora.pipeline.passthrough");
            default -> Component.literal(id);
        };
    }

    @Unique
    private static OptionInstance<String> luciora$pbrFormat(LucioraGpuDevice device) {
        boolean forced = System.getProperty(LucioraConfig.PROPERTY_PBR_FORMAT) != null;
        String initial = LucioraConfig.livePbrFormat();
        var choices = forced ? List.of(initial) : List.of("labpbr", "oldpbr");
        return new OptionInstance<>(
            "luciora.pbrFormat.title",
            OptionInstance.cachedConstantTooltip(Component.translatable(forced ? "luciora.options.forced" : "luciora.pbrFormat.tooltip")),
            (caption, format) -> Component.translatable("luciora.pbrFormat." + format),
            new OptionInstance.Enum<>(choices, Codec.STRING),
            initial,
            format -> {
                try {
                    device.savePbrFormat(format);
                } catch (IOException | JsonParseException | IllegalArgumentException failure) {
                    LoggerFactory.getLogger("luciora").warn("Cannot save PBR format {}", format, failure);
                    luciora$showSaveAlert("luciora.pbrFormat.title", "luciora.options.saveFailed");
                }
            });
    }

    @Unique
    private static OptionInstance<String> luciora$materialLut(LucioraGpuDevice device) {
        boolean forced = System.getProperty(LucioraConfig.PROPERTY_MATERIAL_LUT) != null;
        String initial = LucioraConfig.liveMaterialLut();
        var choices = forced ? List.of(initial) : List.of("full", "gcd");
        return new OptionInstance<>(
            "luciora.materialLut.title",
            OptionInstance.cachedConstantTooltip(Component.translatable(forced ? "luciora.options.forced" : "luciora.materialLut.tooltip")),
            (caption, mode) -> Component.translatable("luciora.materialLut." + mode),
            new OptionInstance.Enum<>(choices, Codec.STRING),
            initial,
            mode -> {
                try {
                    device.saveMaterialLut(mode);
                } catch (IOException | JsonParseException | IllegalArgumentException failure) {
                    LoggerFactory.getLogger("luciora").warn("Cannot save material LUT mode {}", mode, failure);
                    luciora$showSaveAlert("luciora.materialLut.title", "luciora.options.saveFailed");
                }
            });
    }

    @Unique
    private static void luciora$showSaveAlert(String titleKey, String messageKey) {
        var gui = Minecraft.getInstance().gui;
        var parent = gui.screen();
        gui.setScreen(new AlertScreen(() -> gui.setScreen(parent), Component.translatable(titleKey), Component.translatable(messageKey)));
    }
}
