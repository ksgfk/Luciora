package dev.luciora.client.gui;

import com.google.gson.JsonParseException;
import com.mojang.blaze3d.platform.InputConstants;
import dev.luciora.client.config.TitanConfig;
import dev.luciora.client.renderpearl.LucioraGpuDevice;

import java.io.IOException;
import java.util.List;
import java.util.Locale;
import java.util.function.DoubleConsumer;
import java.util.function.DoubleFunction;
import java.util.function.DoubleSupplier;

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

/**
 * Live-preview configuration screen for all 16 luciora:titan pipeline parameters.
 * Hold P while in-world to inspect without UI; only Done persists to config/luciora-pipelines.json.
 */
public final class TitanSettingsScreen extends Screen {
    private static final String PREFIX = "luciora.titan.";
    private static final List<String> PAGES = List.of("image", "lighting", "diagnostics");
    private static final int PAGE_IMAGE = 0;
    private static final int PAGE_LIGHTING = 1;
    private static final int PAGE_DIAGNOSTICS = 2;

    private final Screen parent;
    private final LucioraGpuDevice device;
    private final String originalJson;
    private final TitanConfig original;
    private TitanConfig preview;
    private int page;
    private boolean committed;
    private boolean failed;
    private boolean inspecting;
    private int top;
    private int left;
    private int right;

    private ValueSlider minEvSlider;
    private ValueSlider maxEvSlider;
    private Button vsmCascadesButton;
    private Button pcssButton;
    private Button contactShadowsButton;
    private Button horizonShadowsButton;
    private Button aoQualityButton;
    private ValueSlider aoRadiusSlider;

    public TitanSettingsScreen(Screen parent, LucioraGpuDevice device) {
        super(Component.translatable(PREFIX + "title"));
        this.parent = parent;
        this.device = device;
        this.originalJson = device.activePipelineConfig(TitanConfig.PIPELINE_ID);
        this.original = TitanConfig.fromJson(originalJson);
        this.preview = original;
    }

    @Override
    protected void init() {
        minEvSlider = null;
        maxEvSlider = null;
        vsmCascadesButton = null;
        pcssButton = null;
        contactShadowsButton = null;
        horizonShadowsButton = null;
        aoQualityButton = null;
        aoRadiusSlider = null;

        top = page == PAGE_DIAGNOSTICS ? Math.max(76, height - 166) : Math.max(78, height - 162);
        left = Math.max(6, Math.min((width - 310) / 2, width / 20));
        right = width - left - 150;

        int tabY = Math.min(38, top - 38);
        for (int i = 0; i < PAGES.size(); i++) {
            int tab = i;
            var label = Component.translatable(PREFIX + "page." + PAGES.get(i));
            if (tab == page) {
                label.withColor(0xffda92);
            }
            addRenderableWidget(Button.builder(label, ignored -> {
                page = tab;
                rebuildWidgets();
            }).bounds(width / 2 - 154 + i * 104, tabY, 100, 20).build());
        }

        if (page == PAGE_IMAGE) {
            initImagePage();
        } else if (page == PAGE_LIGHTING) {
            initLightingPage();
        } else {
            initDiagnosticsPage();
        }

        int footerY = height - 28;
        addRenderableWidget(Button.builder(Component.translatable(PREFIX + "reset"), ignored -> {
            preview = TitanConfig.DEFAULT;
            applyPreview();
            rebuildWidgets();
        }).bounds(width / 2 - 154, footerY, 100, 20).build());
        addRenderableWidget(Button.builder(CommonComponents.GUI_CANCEL, ignored -> onClose())
            .bounds(width / 2 - 50, footerY, 100, 20).build());
        addRenderableWidget(Button.builder(CommonComponents.GUI_DONE, ignored -> commit())
            .bounds(width / 2 + 54, footerY, 100, 20).build());
    }

    private void initImagePage() {
        addRenderableWidget(Button.builder(choiceLabel("viewTransform", viewTransformText(preview.viewTransform())), button -> {
            preview = preview.withViewTransform(nextChoice(TitanConfig.VIEW_TRANSFORMS, preview.viewTransform()));
            applyPreview();
            button.setMessage(choiceLabel("viewTransform", viewTransformText(preview.viewTransform())));
        }).bounds(left, top, 150, 20).tooltip(hint("viewTransform")).build());

        addRenderableWidget(Button.builder(toggleLabel("autoExposure", preview.autoExposure()), button -> {
            preview = preview.withAutoExposure(!preview.autoExposure());
            applyPreview();
            button.setMessage(toggleLabel("autoExposure", preview.autoExposure()));
            updateDependentStates();
        }).bounds(left, top + 24, 150, 20).tooltip(hint("autoExposure")).build());

        addRenderableWidget(new ValueSlider(
            left, top + 48, "exposureEv", -8.0, 8.0, 0.1,
            () -> preview.exposureEv(),
            v -> {
                preview = preview.withExposureEv(v);
                applyPreview();
            },
            v -> Component.literal(String.format(Locale.ROOT, "%+.1f EV", v))
        )).setTooltip(hint("exposureEv"));

        minEvSlider = addRenderableWidget(new ValueSlider(
            left, top + 72, "minEv", TitanConfig.EXPOSURE_EV_MIN, TitanConfig.EXPOSURE_EV_MAX, 0.5,
            () -> preview.minEv(),
            v -> {
                preview = preview.withMinEv(v);
                applyPreview();
                if (maxEvSlider != null) {
                    maxEvSlider.syncFromModel();
                }
            },
            v -> Component.literal(String.format(Locale.ROOT, "%+.1f EV", v))
        ));
        minEvSlider.setTooltip(hint("minEv"));

        maxEvSlider = addRenderableWidget(new ValueSlider(
            left, top + 96, "maxEv", TitanConfig.EXPOSURE_EV_MIN, TitanConfig.EXPOSURE_EV_MAX, 0.5,
            () -> preview.maxEv(),
            v -> {
                preview = preview.withMaxEv(v);
                applyPreview();
                if (minEvSlider != null) {
                    minEvSlider.syncFromModel();
                }
            },
            v -> Component.literal(String.format(Locale.ROOT, "%+.1f EV", v))
        ));
        maxEvSlider.setTooltip(hint("maxEv"));

        addRenderableWidget(new ValueSlider(
            right, top, "bloomStrength", TitanConfig.BLOOM_MIN, TitanConfig.BLOOM_MAX, 0.01,
            () -> preview.bloomStrength(),
            v -> {
                preview = preview.withBloomStrength(v);
                applyPreview();
            },
            v -> Component.literal(Math.round(v * 100.0) + "%")
        )).setTooltip(hint("bloomStrength"));

        addRenderableWidget(new ValueSlider(
            right, top + 24, "atmosphereTurbidity", TitanConfig.TURBIDITY_MIN, TitanConfig.TURBIDITY_MAX, 0.1,
            () -> preview.atmosphereTurbidity(),
            v -> {
                preview = preview.withAtmosphereTurbidity(v);
                applyPreview();
            },
            v -> Component.literal(String.format(Locale.ROOT, "%.1f", v))
        )).setTooltip(hint("atmosphereTurbidity"));

        updateDependentStates();
    }

    private void initLightingPage() {
        addRenderableWidget(Button.builder(toggleLabel("shadows", preview.shadows()), button -> {
            preview = preview.withShadows(!preview.shadows());
            applyPreview();
            button.setMessage(toggleLabel("shadows", preview.shadows()));
            updateDependentStates();
        }).bounds(left, top, 150, 20).tooltip(hint("shadows")).build());

        vsmCascadesButton = addRenderableWidget(Button.builder(choiceLabel("vsmCascades", Component.literal(Integer.toString(preview.vsmCascades()))), button -> {
            int next = preview.vsmCascades() >= TitanConfig.VSM_CASCADES_MAX ? TitanConfig.VSM_CASCADES_MIN : preview.vsmCascades() + 1;
            preview = preview.withVsmCascades(next);
            applyPreview();
            button.setMessage(choiceLabel("vsmCascades", Component.literal(Integer.toString(preview.vsmCascades()))));
        }).bounds(left, top + 24, 150, 20).tooltip(hint("vsmCascades")).build());

        pcssButton = addRenderableWidget(Button.builder(toggleLabel("pcss", preview.pcss()), button -> {
            preview = preview.withPcss(!preview.pcss());
            applyPreview();
            button.setMessage(toggleLabel("pcss", preview.pcss()));
        }).bounds(left, top + 48, 150, 20).tooltip(hint("pcss")).build());

        contactShadowsButton = addRenderableWidget(Button.builder(toggleLabel("contactShadows", preview.contactShadows()), button -> {
            preview = preview.withContactShadows(!preview.contactShadows());
            applyPreview();
            button.setMessage(toggleLabel("contactShadows", preview.contactShadows()));
        }).bounds(left, top + 72, 150, 20).tooltip(hint("contactShadows")).build());

        horizonShadowsButton = addRenderableWidget(Button.builder(toggleLabel("horizonShadows", preview.horizonShadows()), button -> {
            preview = preview.withHorizonShadows(!preview.horizonShadows());
            applyPreview();
            button.setMessage(toggleLabel("horizonShadows", preview.horizonShadows()));
        }).bounds(left, top + 96, 150, 20).tooltip(hint("horizonShadows")).build());

        addRenderableWidget(Button.builder(choiceLabel("ao", aoModeText(preview.ao())), button -> {
            preview = preview.withAo(nextChoice(TitanConfig.AO_MODES, preview.ao()));
            applyPreview();
            button.setMessage(choiceLabel("ao", aoModeText(preview.ao())));
            updateDependentStates();
        }).bounds(right, top, 150, 20).tooltip(hint("ao")).build());

        aoQualityButton = addRenderableWidget(Button.builder(choiceLabel("aoQuality", Component.translatable(PREFIX + "aoQuality." + preview.aoQuality())), button -> {
            preview = preview.withAoQuality(nextChoice(TitanConfig.AO_QUALITIES, preview.aoQuality()));
            applyPreview();
            button.setMessage(choiceLabel("aoQuality", Component.translatable(PREFIX + "aoQuality." + preview.aoQuality())));
        }).bounds(right, top + 24, 150, 20).tooltip(hint("aoQuality")).build());

        aoRadiusSlider = addRenderableWidget(new ValueSlider(
            right, top + 48, "aoRadius", TitanConfig.AO_RADIUS_MIN, TitanConfig.AO_RADIUS_MAX, 0.1,
            () -> preview.aoRadius(),
            v -> {
                preview = preview.withAoRadius(v);
                applyPreview();
            },
            v -> Component.literal(String.format(Locale.ROOT, "%.1f m", v))
        ));
        aoRadiusSlider.setTooltip(hint("aoRadius"));

        updateDependentStates();
    }

    private void initDiagnosticsPage() {
        String selected = preview.debugView();
        for (int i = 0; i < TitanConfig.DEBUG_VIEWS.size(); i++) {
            String view = TitanConfig.DEBUG_VIEWS.get(i);
            String key = "debug." + view;
            var label = Component.translatable(PREFIX + key);
            if (selected.equals(view)) {
                label.withColor(0xffda92);
            }
            addRenderableWidget(Button.builder(label, ignored -> {
                preview = preview.withDebugView(view);
                applyPreview();
                rebuildWidgets();
            }).bounds(width / 2 - 154 + (i % 3) * 104, top + (i / 3) * 21, 100, 20).tooltip(hint(key)).build());
        }
    }

    private void updateDependentStates() {
        if (minEvSlider != null) {
            minEvSlider.active = preview.autoExposure();
        }
        if (maxEvSlider != null) {
            maxEvSlider.active = preview.autoExposure();
        }
        if (vsmCascadesButton != null) {
            boolean enabled = preview.shadows();
            vsmCascadesButton.active = enabled;
            pcssButton.active = enabled;
            contactShadowsButton.active = enabled;
            horizonShadowsButton.active = enabled;
        }
        if (aoQualityButton != null) {
            boolean enabled = !"off".equals(preview.ao());
            aoQualityButton.active = enabled;
            aoRadiusSlider.active = enabled;
        }
    }

    private static Component viewTransformText(String value) {
        return Component.translatable(PREFIX + "viewTransform." + value);
    }

    private static Component aoModeText(String value) {
        return "off".equals(value) ? CommonComponents.OPTION_OFF : Component.translatable(PREFIX + "ao." + value);
    }

    private static Component choiceLabel(String key, Component value) {
        return CommonComponents.optionNameValue(Component.translatable(PREFIX + key), value);
    }

    private static Component toggleLabel(String key, boolean enabled) {
        return CommonComponents.optionStatus(Component.translatable(PREFIX + key), enabled);
    }

    private static Tooltip hint(String key) {
        return Tooltip.create(Component.translatable(PREFIX + key + ".tooltip"));
    }

    private static String nextChoice(List<String> values, String current) {
        int index = values.indexOf(current);
        return values.get((index + 1) % values.size());
    }

    private void applyPreview() {
        failed = !device.configureWorldPipeline(TitanConfig.PIPELINE_ID, preview.toJson(), false);
    }

    private void commit() {
        try {
            if (!preview.equals(original)) {
                device.saveWorldPipelineConfig(TitanConfig.PIPELINE_ID, preview.toJson());
            }
            committed = true;
            onClose();
        } catch (IOException | JsonParseException | IllegalArgumentException failure) {
            failed = true;
            LoggerFactory.getLogger("luciora").warn("Cannot save Titan settings", failure);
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
        if (!committed && !preview.equals(original)) {
            device.configureWorldPipeline(TitanConfig.PIPELINE_ID, originalJson, false);
        }
        super.removed();
    }

    @Override
    public void onClose() {
        minecraft.gui.setScreen(parent);
    }

    @Override
    public void extractBackground(GuiGraphicsExtractor graphics) {
        if (inspecting) {
            return;
        }
        if (minecraft.level == null) {
            super.extractBackground(graphics);
        }
        graphics.fill(0, 0, width, 34, 0x85000000);
        if (page == PAGE_DIAGNOSTICS) {
            graphics.fill(width / 2 - 159, top - 16, width / 2 + 159, top + 129, 0x78091119);
        } else {
            int bottom = top + 122;
            graphics.fill(left - 5, top - 16, left + 155, bottom, 0x78091119);
            graphics.fill(right - 5, top - 16, right + 155, bottom, 0x78091119);
        }
        graphics.fill(0, height - 34, width, height, 0x85000000);
    }

    @Override
    protected void extractBlurredBackground(GuiGraphicsExtractor graphics) {
        if (minecraft.level == null) {
            super.extractBlurredBackground(graphics);
        }
    }

    @Override
    public void extractRenderState(GuiGraphicsExtractor graphics) {
        if (inspecting) {
            return;
        }
        super.extractRenderState(graphics);
        graphics.centeredText(font, title, width / 2, 6, -1);
        String hintKey = failed ? "failed" : minecraft.level == null ? "menu" : "preview";
        graphics.centeredText(font, Component.translatable(PREFIX + hintKey), width / 2, 19, failed ? 0xffff8579 : 0xffd9e0ea);
        if (page == PAGE_DIAGNOSTICS) {
            graphics.centeredText(font, Component.translatable(PREFIX + "debugHint"), width / 2, top - 12, 0xffffdd99);
        } else if (page == PAGE_IMAGE) {
            graphics.centeredText(font, Component.translatable(PREFIX + "section.exposure"), left + 75, top - 12, 0xffffdd99);
            graphics.centeredText(font, Component.translatable(PREFIX + "section.atmosphere"), right + 75, top - 12, 0xffffdd99);
        } else {
            graphics.centeredText(font, Component.translatable(PREFIX + "section.shadows"), left + 75, top - 12, 0xffffdd99);
            graphics.centeredText(font, Component.translatable(PREFIX + "section.ao"), right + 75, top - 12, 0xffffdd99);
        }
    }

    private final class ValueSlider extends AbstractSliderButton {
        private final String key;
        private final double min;
        private final double max;
        private final double step;
        private final DoubleSupplier getter;
        private final DoubleConsumer setter;
        private final DoubleFunction<Component> formatter;

        ValueSlider(
            int x,
            int y,
            String key,
            double min,
            double max,
            double step,
            DoubleSupplier getter,
            DoubleConsumer setter,
            DoubleFunction<Component> formatter) {
            super(x, y, 150, 20, Component.empty(), 0.0);
            this.key = key;
            this.min = min;
            this.max = max;
            this.step = step;
            this.getter = getter;
            this.setter = setter;
            this.formatter = formatter;
            syncFromModel();
        }

        void syncFromModel() {
            double current = getter.getAsDouble();
            value = Math.clamp((current - min) / (max - min), 0.0, 1.0);
            updateMessage();
        }

        @Override
        protected void updateMessage() {
            setMessage(CommonComponents.optionNameValue(Component.translatable(PREFIX + key), formatter.apply(getter.getAsDouble())));
        }

        @Override
        protected void applyValue() {
            double raw = min + value * (max - min);
            double snapped = Math.clamp(Math.round(raw / step) * step, min, max);
            double rounded = Math.round(snapped * 100.0) / 100.0;
            if (Math.abs(rounded - getter.getAsDouble()) >= 1e-4) {
                setter.accept(rounded);
            }
            updateMessage();
        }
    }
}
