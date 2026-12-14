package dev.luciora.client.gui;

import com.google.gson.JsonObject;
import com.mojang.blaze3d.platform.InputConstants;
import dev.luciora.client.config.UrpQuality;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.io.IOException;
import java.util.List;
import java.util.Locale;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.client.gui.components.AbstractSliderButton;
import net.minecraft.client.gui.components.Button;
import net.minecraft.client.gui.components.Tooltip;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.input.KeyEvent;
import net.minecraft.client.input.MouseButtonEvent;
import net.minecraft.network.chat.CommonComponents;
import net.minecraft.network.chat.Component;
import org.slf4j.LoggerFactory;

/** Keep the world sharp while previewing. Only Done persists changes, including across resource reloads. */
public final class UrpSettingsScreen extends Screen {
    private static final String PREFIX = "luciora.urp.";
    private static final List<String> SLIDERS = List.of("exposureEv", "ambientOcclusion", "indirectLight", "lightShafts", "bloom");
    private static final List<String> CHOICES = List.of("tonemapOperator", "shadowResolution", "waterReflections", "antiAliasing", "renderScale");
    private static final List<String> ADVANCED = List.of("sharpness", "localShadows", "contactShadows", "coloredShadows", "surfaceReflections", "terrainOcclusion",
                                                         "autoExposure", "softParticles", "heatHaze", "lensEffects", "translucencyMode", "waterInteractions");
    private static final List<String> VIEWS = List.of("off", "albedo", "normal", "roughnessF0", "motionVectors", "reactiveMask",
                                                      "clusteredLights", "gtao", "bentNormal", "ssgi", "ssr", "waterMask", "hiZ", "froxels", "shadows",
                                                      "waterDepth", "skyLight", "blockLight");
    private static final List<String> PAGES = List.of("image", "advanced", "diagnostics");
    private static final List<String> MODES = List.of("auto", "tiled_oit", "sorted_forward");
    private static final int DEFAULT = 0, ADVANCED_PAGE = 1, DIAGNOSTICS = 2;
    private int page;
    private Button preset;
    private final Screen parent;
    private final LucioraGpuDevice device;
    private final JsonObject original;
    private final JsonObject preview;
    private boolean committed;
    private boolean failed;
    private boolean inspecting;
    private int top, left, right;

    public UrpSettingsScreen(Screen parent, LucioraGpuDevice device) {
        super(Component.translatable(PREFIX + "title"));
        this.parent = parent;
        this.device = device;
        original = device.urpSettings();
        preview = original.deepCopy();
    }

    @Override
    protected void init() {
        top = height - (page == DEFAULT ? 161 : 171);
        left = Math.max(6, Math.min((width - 306) / 2, width / 20));
        right = width - left - 150;
        if (page == DIAGNOSTICS) {
            String selected = choice("debugView", "off");
            for (int i = 0; i < VIEWS.size(); ++i) {
                String view = VIEWS.get(i);
                String key = "debug." + view;
                var label = Component.translatable(PREFIX + key);
                if (selected.equals(view)) label.withColor(0xffda92);
                addRenderableWidget(Button.builder(label, button -> {
                    if (view.equals("off")) preview.remove("debugView");
                    else preview.addProperty("debugView", view);
                    refresh();
                    rebuildWidgets();
                }).bounds(width / 2 - 153 + i % 3 * 104, top + i / 3 * 21, 98, 20).tooltip(hint(key)).build());
            }
        } else if (page == ADVANCED_PAGE) {
            for (int i = 0; i < ADVANCED.size(); ++i)
                addControl(ADVANCED.get(i), i < 6 ? left : right, top + i % 6 * 21);
        } else {
            for (int i = 0; i < SLIDERS.size(); ++i) addControl(SLIDERS.get(i), left, top + i * 24);
            for (int i = 0; i < CHOICES.size(); ++i) addControl(CHOICES.get(i), right, top + i * 24);
        }
        int footer = height - 28;
        addRenderableWidget(Button.builder(Component.translatable(PREFIX + "reset"), ignored -> {
            preview.entrySet().clear();
            refresh();
            rebuildWidgets();
        }).bounds(width / 2 - 153, footer, 98, 20).build());
        addRenderableWidget(Button.builder(CommonComponents.GUI_CANCEL, ignored -> onClose()).bounds(width / 2 - 49, footer, 98, 20).build());
        addRenderableWidget(Button.builder(CommonComponents.GUI_DONE, ignored -> commit()).bounds(width / 2 + 55, footer, 98, 20).build());
        int y = Math.min(37, top - 38);
        for (int i = 0; i < PAGES.size(); ++i) {
            int tab = i;
            var label = Component.translatable(PREFIX + "page." + PAGES.get(i));
            if (tab == page) label.withColor(0xffda92);
            addRenderableWidget(Button.builder(label, button -> {
                page = tab;
                rebuildWidgets();
            }).bounds(width / 2 - 153 + i * 64, y, 61, 20).build());
        }
        preset = addRenderableWidget(Button.builder(presetLabel(), button -> {
            var quality = UrpQuality.match(preview);
            var levels = UrpQuality.values();
            var next = quality == null ? UrpQuality.HIGH : levels[(quality.ordinal() + 1) % levels.length];
            next.apply(preview);
            refresh();
            rebuildWidgets();
        }).bounds(width / 2 + 39, y, 114, 20).tooltip(hint("preset")).build());
    }

    private Component presetLabel() {
        var current = UrpQuality.match(preview);
        var label = Component.translatable(PREFIX + "preset." + (current == null ? "custom" : current.id()));
        return CommonComponents.optionNameValue(Component.translatable(PREFIX + "preset"), label);
    }

    private void addControl(String key, int x, int y) {
        if (SLIDERS.contains(key) || key.equals("sharpness")) {
            addRenderableWidget(new StrengthSlider(x, y, key)).setTooltip(hint(key));
        } else {
            addRenderableWidget(Button.builder(choiceLabel(key), button -> {
                cycle(key);
                refresh();
                button.setMessage(choiceLabel(key));
            }).bounds(x, y, 150, 20).tooltip(hint(key)).build());
        }
    }

    private static Tooltip hint(String key) {
        return Tooltip.create(Component.translatable(PREFIX + key + ".tooltip"));
    }

    private boolean enabled(String key) {
        return !preview.has(key) || preview.get(key).getAsBoolean();
    }

    private double number(String key, double fallback) {
        return preview.has(key) ? preview.get(key).getAsDouble() : fallback;
    }

    private String choice(String key, String fallback) {
        return preview.has(key) ? preview.get(key).getAsString() : fallback;
    }

    private int waterMode() {
        return (enabled("waterReflections") ? 1 : 0) | (enabled("waterRefraction") ? 2 : 0);
    }

    private Component choiceLabel(String key) {
        Component value = switch (key) {
            case "tonemapOperator" -> Component.translatable(PREFIX + choice(key, "agx"));
            case "shadowResolution" -> {
                int resolution = (int)number(key, 1536);
                yield resolution == 0 ? CommonComponents.OPTION_OFF : Component.literal(Integer.toString(resolution));
            }
            case "translucencyMode" -> Component.translatable(PREFIX + choice(key, "auto"));
            case "waterReflections" -> switch (waterMode()) {
                case 1 -> Component.translatable(PREFIX + "water.mirror");
                case 2 -> Component.translatable(PREFIX + "water.refract");
                case 3 -> Component.translatable(PREFIX + "water.both");
                default -> CommonComponents.OPTION_OFF;
            };
            case "localShadows" -> {
                int count = (int)number(key, 2);
                yield count == 0 ? CommonComponents.OPTION_OFF : Component.literal(Integer.toString(count));
            }
            case "antiAliasing" -> enabled(key) ? Component.translatable(PREFIX + (enabled("temporalAntiAliasing") ? "temporal" : "spatial")) : CommonComponents.OPTION_OFF;
            case "renderScale" -> percent(number(key, 1));
            default -> CommonComponents.optionStatus(enabled(key));
        };
        return CommonComponents.optionNameValue(Component.translatable(PREFIX + key), value);
    }

    private void cycle(String key) {
        switch (key) {
            case "tonemapOperator" -> preview.addProperty(key, switch (choice(key, "agx")) {
                case "agx" -> "aces";
                case "aces" -> "neutral";
                default -> "agx";
            });
            case "shadowResolution" -> preview.addProperty(key, switch ((int)number(key, 1536)) {
                case 0 -> 1024;
                case 1024 -> 1536;
                case 1536 -> 2048;
                default -> 0;
            });
            case "translucencyMode" -> preview.addProperty(key, MODES.get((MODES.indexOf(choice(key, "auto")) + 1) % MODES.size()));
            case "waterReflections" -> {
                int mode = (waterMode() + 3) % 4;
                preview.addProperty(key, (mode & 1) != 0);
                preview.addProperty("waterRefraction", (mode & 2) != 0);
            }
            case "localShadows" -> preview.addProperty(key, ((int)number(key, 2) + 1) % 5);
            case "antiAliasing" -> {
                boolean off = !enabled(key);
                preview.addProperty(key, off || enabled("temporalAntiAliasing"));
                preview.addProperty("temporalAntiAliasing", off);
            }
            case "renderScale" -> {
                double scale = number(key, 1);
                preview.addProperty(key, scale > .85 ? .85 : scale > .75 ? .75 : scale > .67 ? .67 : scale > .50 ? .50 : 1);
            }
            default -> preview.addProperty(key, !enabled(key));
        }
    }

    private static Component percent(double value) {
        return Component.literal(Math.round(value * 100) + "%");
    }

    private void refresh() {
        device.previewUrpSettings(preview);
        preset.setMessage(presetLabel());
        failed = false;
    }

    private void commit() {
        try {
            if (!preview.equals(original))
                device.saveUrpSettings();
            committed = true;
            onClose();
        } catch (IOException | IllegalArgumentException failure) {
            failed = true;
            LoggerFactory.getLogger("luciora").warn("Cannot save URP settings", failure);
        }
    }

    @Override
    public boolean keyPressed(KeyEvent event) {
        if (event.key() == InputConstants.KEY_P && minecraft.level != null) {
            inspecting = true;
            return true;
        }
        return inspecting && !event.isEscape() || super.keyPressed(event);
    }

    @Override
    public boolean keyReleased(KeyEvent event) {
        if (event.key() == InputConstants.KEY_P && inspecting) {
            inspecting = false;
            return true;
        }
        return super.keyReleased(event);
    }

    @Override
    public boolean mouseClicked(MouseButtonEvent event, boolean doubleClick) {
        return inspecting || super.mouseClicked(event, doubleClick);
    }

    @Override
    public void removed() {
        inspecting = false;
        if (!committed && !preview.equals(original))
            device.previewUrpSettings(original);
        super.removed();
    }

    @Override
    public void onClose() {
        minecraft.gui.setScreen(parent);
    }

    @Override
    public void extractBackground(GuiGraphicsExtractor graphics) {
        if (inspecting)
            return;
        if (minecraft.level == null)
            super.extractBackground(graphics);
        graphics.fill(0, 0, width, 35, 0x85000000);
        if (page == DIAGNOSTICS) {
            graphics.fill(width / 2 - 158, top - 18, width / 2 + 158, top + 121, 0x78091119);
        } else {
            int bottom = height - 40;
            graphics.fill(left - 5, top - 18, left + 155, bottom, 0x78091119);
            graphics.fill(right - 5, top - 18, right + 155, bottom, 0x78091119);
        }
        graphics.fill(0, height - 35, width, height, 0x85000000);
    }

    @Override
    protected void extractBlurredBackground(GuiGraphicsExtractor graphics) {
        if (minecraft.level == null)
            super.extractBlurredBackground(graphics);
    }

    @Override
    public void extractRenderState(GuiGraphicsExtractor graphics) {
        if (inspecting)
            return;
        super.extractRenderState(graphics);
        graphics.centeredText(font, title, width / 2, 6, -1);
        String hint = failed ? "failed" : minecraft.level == null ? "menu" : "preview";
        graphics.centeredText(font, Component.translatable(PREFIX + hint), width / 2, 20, failed ? 0xffff8579 : 0xffd9e0ea);
        if (page == DIAGNOSTICS) {
            graphics.centeredText(font, Component.translatable(PREFIX + "debugHint"), width / 2, top - 13, 0xffffdd99);
        } else {
            graphics.centeredText(font, Component.translatable(PREFIX + (page == DEFAULT ? "light" : "detail")), left + 75, top - 13, 0xffffdd99);
            graphics.centeredText(font, Component.translatable(PREFIX + (page == DEFAULT ? "quality" : "camera")), right + 75, top - 13, 0xffffdd99);
        }
    }

    private final class StrengthSlider extends AbstractSliderButton {
        private final String key;
        private final boolean exposure;
        private final double start, extent, fallback;

        StrengthSlider(int x, int y, String key) {
            super(x, y, 150, 20, Component.empty(), 0);
            this.key = key;
            exposure = key.equals("exposureEv");
            start = exposure ? -3 : 0;
            extent = exposure ? 6 : key.equals("sharpness") ? 1 : 2;
            fallback = exposure ? 0 : key.equals("sharpness") ? .48 : 1;
            value = Math.clamp((number(key, fallback) - start) / extent, 0, 1);
            updateMessage();
        }

        @Override
        protected void updateMessage() {
            Component amount = exposure ? Component.literal(String.format(Locale.ROOT, "%+.2f EV", number(key, 0))) : percent(number(key, fallback));
            setMessage(CommonComponents.optionNameValue(Component.translatable(PREFIX + key), amount));
        }

        @Override
        protected void applyValue() {
            double next = Math.round((start + value * extent) * 100) / 100.0;
            if (next != number(key, fallback)) {
                preview.addProperty(key, next);
                refresh();
            }
        }
    }
}
