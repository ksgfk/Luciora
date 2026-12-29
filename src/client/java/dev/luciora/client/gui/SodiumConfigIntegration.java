package dev.luciora.client.gui;

import com.google.gson.JsonParseException;
import com.mojang.blaze3d.systems.RenderSystem;
import dev.luciora.client.config.LucioraConfig;
import dev.luciora.client.config.LucioraConfig.PresentationLatency;
import dev.luciora.client.config.TitanConfig;
import dev.luciora.client.renderpearl.LucioraGpuDevice;

import java.io.IOException;
import java.util.EnumSet;
import java.util.Set;

import net.caffeinemc.mods.sodium.api.config.ConfigEntryPoint;
import net.caffeinemc.mods.sodium.api.config.StorageEventHandler;
import net.caffeinemc.mods.sodium.api.config.option.OptionFlag;
import net.caffeinemc.mods.sodium.api.config.structure.ConfigBuilder;
import net.caffeinemc.mods.sodium.api.config.structure.OptionGroupBuilder;
import net.minecraft.client.Minecraft;
import net.minecraft.client.PreferredGraphicsApi;
import net.minecraft.network.chat.Component;
import net.minecraft.resources.Identifier;
import org.slf4j.LoggerFactory;

/**
 * Optional Sodium 0.9.4 config integration loaded only when Sodium is present.
 * Fixes Sodium's fixed-size PreferredGraphicsApi label table and exposes Luciora settings in Sodium's UI.
 */
public final class SodiumConfigIntegration implements ConfigEntryPoint {
    private static final StorageEventHandler NOOP_STORAGE = () -> {};

    private enum BackBufferChoice {
        AUTO(0),
        TWO(2),
        THREE(3);

        final int count;

        BackBufferChoice(int count) {
            this.count = count;
        }

        Component label() {
            return count == 0
                ? Component.translatable("luciora.presentation.backBufferCount.auto")
                : Component.literal(Integer.toString(count));
        }

        static BackBufferChoice of(int count) {
            return switch (count) {
                case 2 -> TWO;
                case 3 -> THREE;
                default -> AUTO;
            };
        }
    }

    private enum WorldPipelineChoice {
        VANILLA("luciora:vanilla", "luciora.pipeline.vanilla"),
        TITAN("luciora:titan", "luciora.pipeline.titan"),
        PASSTHROUGH("luciora:passthrough", "luciora.pipeline.passthrough");

        final String id;
        final String key;

        WorldPipelineChoice(String id, String key) {
            this.id = id;
            this.key = key;
        }

        Component label() {
            return Component.translatable(key);
        }

        static WorldPipelineChoice fromId(String id) {
            for (var choice : values()) {
                if (choice.id.equals(id)) {
                    return choice;
                }
            }
            return null;
        }
    }

    private enum PbrFormatChoice {
        LABPBR("labpbr"),
        OLDPBR("oldpbr");

        final String id;

        PbrFormatChoice(String id) {
            this.id = id;
        }

        Component label() {
            return Component.translatable("luciora.pbrFormat." + id);
        }

        static PbrFormatChoice of(String id) {
            return "oldpbr".equalsIgnoreCase(id) ? OLDPBR : LABPBR;
        }
    }

    private enum MaterialLutChoice {
        FULL("full"),
        GCD("gcd");

        final String id;

        MaterialLutChoice(String id) {
            this.id = id;
        }

        Component label() {
            return Component.translatable("luciora.materialLut." + id);
        }

        static MaterialLutChoice of(String id) {
            return "gcd".equalsIgnoreCase(id) ? GCD : FULL;
        }
    }

    @Override
    public void registerConfigLate(ConfigBuilder builder) {
        boolean hasRuntime = LucioraConfig.runtimeAvailability().available();
        LucioraGpuDevice device = RenderSystem.tryGetDevice() instanceof LucioraGpuDevice luciora ? luciora : null;
        if (!hasRuntime && device == null) {
            return;
        }

        var mod = builder.registerOwnModOptions();
        if (hasRuntime) {
            Identifier graphicsApiId = Identifier.fromNamespaceAndPath("sodium", "general.graphics_api");
            mod.registerOptionOverlay(
                graphicsApiId,
                builder.createEnumOption(graphicsApiId, PreferredGraphicsApi.class)
                    .setElementNameProvider(PreferredGraphicsApi::caption));
        }

        if (device == null) {
            return;
        }

        Identifier improvedTransparencyId = Identifier.fromNamespaceAndPath("sodium", "quality.graphics");
        mod.registerOptionOverlay(
            improvedTransparencyId,
            builder.createBooleanOption(improvedTransparencyId)
                .setFlags(OptionFlag.REQUIRES_GAME_RESTART));

        var presentationGroup = builder.createOptionGroup();
        addPresentationLatencyOption(builder, presentationGroup, device);
        addBackBufferOption(builder, presentationGroup, device);

        var pipelineGroup = builder.createOptionGroup();
        addWorldPipelineOption(builder, pipelineGroup, device);
        boolean titanActive = TitanConfig.PIPELINE_ID.equals(device.worldPipeline());
        pipelineGroup.addOption(builder.createExternalButtonOption(Identifier.fromNamespaceAndPath("luciora", "titan_settings"))
            .setName(Component.translatable("luciora.titan.settings"))
            .setTooltip(Component.translatable(titanActive ? "luciora.titan.menu" : "luciora.titan.requiresTitan"))
            .setEnabled(titanActive)
            .setScreenConsumer(parent -> Minecraft.getInstance().gui.setScreen(new TitanSettingsScreen(parent, device))));
        addPbrFormatOption(builder, pipelineGroup, device);
        addMaterialLutOption(builder, pipelineGroup, device);

        mod.addPage(builder.createOptionPage()
            .setName(Component.translatable("luciora.options.header"))
            .addOptionGroup(presentationGroup)
            .addOptionGroup(pipelineGroup));
    }

    private static void addPresentationLatencyOption(
        ConfigBuilder builder,
        OptionGroupBuilder group,
        LucioraGpuDevice device) {
        boolean forced = System.getProperty(LucioraConfig.PROPERTY_PRESENTATION_LATENCY) != null;
        boolean reflex = device.supportsLowLatency();
        Set<PresentationLatency> allowed = forced
            ? Set.of(device.presentationLatency())
            : reflex
                ? Set.of(PresentationLatency.AUTO, PresentationLatency.REFLEX, PresentationLatency.REFLEX_BOOST)
                : Set.of(PresentationLatency.AUTO, PresentationLatency.LOW);
        PresentationLatency defaultVal = forced ? device.presentationLatency() : PresentationLatency.AUTO;
        group.addOption(builder.createEnumOption(Identifier.fromNamespaceAndPath("luciora", "presentation_latency"), PresentationLatency.class)
            .setName(Component.translatable(reflex ? "luciora.presentation.reflexTitle" : "luciora.presentation.latency"))
            .setTooltip(Component.translatable(forced ? "luciora.options.forced" : "luciora.presentation.tooltip"))
            .setElementNameProvider(mode -> Component.translatable(reflex && mode == PresentationLatency.AUTO
                ? "luciora.presentation.reflex_off"
                : "luciora.presentation." + mode.id()))
            .setAllowedValues(allowed)
            .setDefaultValue(defaultVal)
            .setEnabled(!forced)
            .setStorageHandler(NOOP_STORAGE)
            .setBinding(
                device::setPresentationLatency,
                () -> {
                    var current = device.presentationLatency();
                    return current == PresentationLatency.OFF && !forced ? PresentationLatency.AUTO : current;
                }));
    }

    private static void addBackBufferOption(
        ConfigBuilder builder,
        OptionGroupBuilder group,
        LucioraGpuDevice device) {
        boolean forced = System.getProperty(LucioraConfig.PROPERTY_BACK_BUFFER_COUNT) != null;
        BackBufferChoice initial = BackBufferChoice.of(device.backBufferCount());
        group.addOption(builder.createEnumOption(Identifier.fromNamespaceAndPath("luciora", "back_buffer_count"), BackBufferChoice.class)
            .setName(Component.translatable("luciora.presentation.backBufferCount"))
            .setTooltip(Component.translatable(forced ? "luciora.options.forced" : "luciora.presentation.backBufferCount.tooltip"))
            .setElementNameProvider(BackBufferChoice::label)
            .setAllowedValues(forced ? Set.of(initial) : EnumSet.allOf(BackBufferChoice.class))
            .setDefaultValue(forced ? initial : BackBufferChoice.AUTO)
            .setEnabled(!forced)
            .setStorageHandler(NOOP_STORAGE)
            .setBinding(
                choice -> device.setBackBufferCount(choice.count),
                () -> BackBufferChoice.of(device.backBufferCount())));
    }

    private static void addWorldPipelineOption(
        ConfigBuilder builder,
        OptionGroupBuilder group,
        LucioraGpuDevice device) {
        boolean forced = System.getProperty(LucioraConfig.PROPERTY_WORLD_PIPELINE) != null;
        String currentId = forced ? device.worldPipeline() : device.savedWorldPipeline();
        WorldPipelineChoice currentChoice = WorldPipelineChoice.fromId(currentId);
        if (currentChoice == null) {
            return;
        }
        Set<WorldPipelineChoice> allowed = EnumSet.noneOf(WorldPipelineChoice.class);
        if (forced) {
            allowed.add(currentChoice);
        } else {
            allowed.add(WorldPipelineChoice.VANILLA);
            for (var entry : device.registeredWorldPipelines()) {
                var parsed = WorldPipelineChoice.fromId(entry.id());
                if (parsed != null && parsed != WorldPipelineChoice.PASSTHROUGH) {
                    allowed.add(parsed);
                }
            }
            allowed.add(currentChoice);
        }
        group.addOption(builder.createEnumOption(Identifier.fromNamespaceAndPath("luciora", "world_pipeline"), WorldPipelineChoice.class)
            .setName(Component.translatable("luciora.pipeline.title"))
            .setTooltip(Component.translatable(forced ? "luciora.pipeline.forced" : "luciora.pipeline.tooltip"))
            .setElementNameProvider(WorldPipelineChoice::label)
            .setAllowedValues(allowed)
            .setDefaultValue(forced ? currentChoice : WorldPipelineChoice.VANILLA)
            .setEnabled(!forced)
            .setFlags(OptionFlag.REQUIRES_GAME_RESTART)
            .setStorageHandler(NOOP_STORAGE)
            .setBinding(
                choice -> {
                    try {
                        device.saveWorldPipeline(choice.id);
                    } catch (IOException | JsonParseException | IllegalArgumentException failure) {
                        LoggerFactory.getLogger("luciora").warn("Cannot save world pipeline {}", choice.id, failure);
                    }
                },
                () -> {
                    var saved = WorldPipelineChoice.fromId(forced ? device.worldPipeline() : device.savedWorldPipeline());
                    return saved != null ? saved : WorldPipelineChoice.VANILLA;
                }));
    }

    private static void addPbrFormatOption(
        ConfigBuilder builder,
        OptionGroupBuilder group,
        LucioraGpuDevice device) {
        boolean forced = System.getProperty(LucioraConfig.PROPERTY_PBR_FORMAT) != null;
        PbrFormatChoice initial = PbrFormatChoice.of(LucioraConfig.livePbrFormat());
        var option = builder.createEnumOption(Identifier.fromNamespaceAndPath("luciora", "pbr_format"), PbrFormatChoice.class)
            .setName(Component.translatable("luciora.pbrFormat.title"))
            .setTooltip(Component.translatable(forced ? "luciora.options.forced" : "luciora.pbrFormat.tooltip"))
            .setElementNameProvider(PbrFormatChoice::label)
            .setAllowedValues(forced ? Set.of(initial) : EnumSet.allOf(PbrFormatChoice.class))
            .setDefaultValue(forced ? initial : PbrFormatChoice.LABPBR)
            .setEnabled(!forced)
            .setStorageHandler(NOOP_STORAGE)
            .setBinding(
                choice -> {
                    try {
                        device.savePbrFormat(choice.id);
                    } catch (IOException | JsonParseException | IllegalArgumentException failure) {
                        LoggerFactory.getLogger("luciora").warn("Cannot save PBR format {}", choice.id, failure);
                    }
                },
                () -> PbrFormatChoice.of(LucioraConfig.livePbrFormat()));
        if (device.extractionProfile().pbrAtlases()) {
            option.setFlags(OptionFlag.REQUIRES_ASSET_RELOAD);
        }
        group.addOption(option);
    }

    private static void addMaterialLutOption(
        ConfigBuilder builder,
        OptionGroupBuilder group,
        LucioraGpuDevice device) {
        boolean forced = System.getProperty(LucioraConfig.PROPERTY_MATERIAL_LUT) != null;
        MaterialLutChoice initial = MaterialLutChoice.of(LucioraConfig.liveMaterialLut());
        var option = builder.createEnumOption(Identifier.fromNamespaceAndPath("luciora", "material_lut"), MaterialLutChoice.class)
            .setName(Component.translatable("luciora.materialLut.title"))
            .setTooltip(Component.translatable(forced ? "luciora.options.forced" : "luciora.materialLut.tooltip"))
            .setElementNameProvider(MaterialLutChoice::label)
            .setAllowedValues(forced ? Set.of(initial) : EnumSet.allOf(MaterialLutChoice.class))
            .setDefaultValue(forced ? initial : MaterialLutChoice.FULL)
            .setEnabled(!forced)
            .setStorageHandler(NOOP_STORAGE)
            .setBinding(
                choice -> {
                    try {
                        device.saveMaterialLut(choice.id);
                    } catch (IOException | JsonParseException | IllegalArgumentException failure) {
                        LoggerFactory.getLogger("luciora").warn("Cannot save material LUT mode {}", choice.id, failure);
                    }
                },
                () -> MaterialLutChoice.of(LucioraConfig.liveMaterialLut()));
        if (device.extractionProfile().materialLut()) {
            option.setFlags(OptionFlag.REQUIRES_ASSET_RELOAD);
        }
        group.addOption(option);
    }
}
