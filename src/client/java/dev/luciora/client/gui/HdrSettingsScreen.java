package dev.luciora.client.gui;

import dev.luciora.bridge.NativeRenderer.DisplayStatus;
import dev.luciora.client.config.LucioraConfig.HdrLuminance;
import dev.luciora.client.config.LucioraConfig.HdrMode;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.util.ArrayList;
import java.util.List;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.client.gui.components.AbstractSliderButton;
import net.minecraft.client.gui.components.Button;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.network.chat.CommonComponents;
import net.minecraft.network.chat.Component;

public final class HdrSettingsScreen extends Screen {
    private final Screen parent;
    private final LucioraGpuDevice device;
    private final List<LuminanceSlider> sliders = new ArrayList<>();
    private DisplayStatus status;

    public HdrSettingsScreen(Screen parent, LucioraGpuDevice device) {
        super(Component.translatable("luciora.hdr.settings"));
        this.parent = parent;
        this.device = device;
    }

    @Override
    protected void init() {
        status = device.nativeRenderer().displayStatus();
        sliders.clear();
        int left = width / 2 - 100;
        int top = Math.max(42, height / 2 - 48);
        var mode = addRenderableWidget(Button.builder(modeLabel(), button -> {
                                                 var next = switch (device.hdrSettings().mode()) {
                                                     case AUTO -> HdrMode.OFF;
                                                     case OFF -> HdrMode.SCRGB;
                                                     case SCRGB -> HdrMode.HDR10;
                                                     case HDR10 -> HdrMode.AUTO;
                                                 };
                                                 device.setHdrMode(next);
                                                 button.setMessage(modeLabel());
                                             }).bounds(left, top, 200, 20).build());
        mode.active = System.getProperty("luciora.presentation.hdrMode") == null;
        for (var control : HdrLuminance.values()) {
            top += 24;
            var slider = addRenderableWidget(new LuminanceSlider(left, top, control));
            slider.active = System.getProperty("luciora.presentation." + control.field) == null;
            sliders.add(slider);
        }
        addRenderableWidget(Button.builder(CommonComponents.GUI_DONE, b -> onClose()).bounds(left, height - 25, 200, 20).build());
    }

    private Component modeLabel() {
        return Component.translatable("luciora.hdr.mode", Component.translatable("luciora.hdr." + device.hdrSettings().mode().id()));
    }

    @Override
    public void tick() {
        status = device.nativeRenderer().displayStatus();
        sliders.forEach(LuminanceSlider::updateMessage);
    }

    @Override
    public void extractBackground(GuiGraphicsExtractor graphics, int x, int y, float delta) {
        if (minecraft.level == null) {
            super.extractBackground(graphics, x, y, delta);
            return;
        }
        graphics.fill(0, 0, width, 38, 0x85000000);
        graphics.fill(0, height - 30, width, height, 0x85000000);
    }

    @Override
    protected void extractBlurredBackground(GuiGraphicsExtractor graphics) {
        if (minecraft.level == null)
            super.extractBlurredBackground(graphics);
    }

    @Override
    public void extractRenderState(GuiGraphicsExtractor graphics, int x, int y, float delta) {
        super.extractRenderState(graphics, x, y, delta);
        graphics.centeredText(font, title, width / 2, 5, -1);
        String output = switch (status.outputMode()) { case 1 -> "scRGB"; case 2 -> "HDR10"; default -> "SDR"; };
        Component line = status.hdrSupported() ? Component.translatable("luciora.hdr.status", output, measured(status.whiteNits()), measured(status.peakNits()))
                                               : Component.translatable("luciora.hdr.unavailable");
        graphics.centeredText(font, line, width / 2, 21, -1);
    }

    private static String measured(float value) {
        return value > 0 ? Integer.toString(Math.round(value)) : "—";
    }

    @Override
    public void onClose() {
        minecraft.gui.setScreen(parent);
    }

    private final class LuminanceSlider extends AbstractSliderButton {
        private final HdrLuminance control;
        LuminanceSlider(int x, int y, HdrLuminance control) {
            super(x, y, 200, 20, Component.empty(), 0);
            this.control = control;
            int nits = device.hdrSettings().value(control);
            value = nits == 0 ? 0 : (1.0 + (nits - control.min) / (double)control.step) / steps();
            updateMessage();
        }
        private int steps() {
            return 1 + (control.max - control.min) / control.step;
        }
        @Override
        protected void applyValue() {
            int index = (int)Math.round(value * steps());
            int nits = index == 0 ? 0 : control.min + (index - 1) * control.step;
            if (device.hdrSettings().value(control) != nits)
                device.setHdrLuminance(control, nits);
        }
        @Override
        protected void updateMessage() {
            int nits = device.hdrSettings().value(control);
            float effective = switch (control) {
                case PEAK -> status.effectivePeakNits();
                case PAPER -> status.effectivePaperWhiteNits();
                case UI -> status.effectiveUiNits();
            };
            Component label = nits == 0 ? Component.translatable("luciora.hdr.automaticNits", Math.round(effective)) : Component.literal(nits + " cd/m²");
            setMessage(Component.translatable("luciora.hdr." + control.field, label));
        }
    }
}
