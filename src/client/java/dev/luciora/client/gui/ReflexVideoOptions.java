package dev.luciora.client.gui;

import com.mojang.serialization.Codec;
import dev.luciora.client.config.ReflexConfig;
import dev.luciora.client.config.ReflexOverlayMode;
import dev.luciora.client.reflex.ReflexController;
import dev.luciora.client.reflex.ReflexMode;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import net.minecraft.ChatFormatting;
import net.minecraft.client.Minecraft;
import net.minecraft.client.OptionInstance;
import net.minecraft.client.Options;
import net.minecraft.client.PreferredGraphicsApi;
import net.minecraft.client.gui.components.Button;
import net.minecraft.client.gui.components.CycleButton;
import net.minecraft.client.gui.components.OptionsList;
import net.minecraft.client.gui.components.Tooltip;
import net.minecraft.network.chat.CommonComponents;
import net.minecraft.network.chat.Component;
import net.minecraft.util.Util;

import static dev.luciora.client.gui.ReflexText.PREFIX;
import static dev.luciora.client.gui.ReflexText.option;

/** Owned by one video settings list, including after a monitor change rebuilds the screen. */
public final class ReflexVideoOptions {
    private final Minecraft minecraft;
    private final OptionsList list;
    private final ReflexController reflex;
    private final ReflexConfig config;
    private final CycleButton<ReflexMode> mode;
    private CycleButton<PreferredGraphicsApi> backend;
    private CycleButton<Boolean> dxgi;
    private CycleButton<Boolean> flash;
    private Button benchmark;
    private State previous;

    public ReflexVideoOptions(Minecraft minecraft, OptionsList list, ReflexController reflex) {
        this.minecraft = minecraft;
        this.list = list;
        this.reflex = reflex;
        config = reflex.config();
        var modeOption = new OptionInstance<>(PREFIX + "mode", this::modeTooltip,
                (caption, value) -> ReflexText.mode(value), values(ReflexMode.values()), config.mode(), value -> {
                    config.setMode(value);
                    config.save();
                });
        list.addBig(modeOption);
        mode = cycleButton(modeOption);
    }

    public void addTelemetry() {
        Options options = minecraft.options;
        backend = cycleButton(options.preferredGraphicsBackend());
        dxgi = cycleButton(options.preferDXGIPresent());
        list.addHeader(option("header").withStyle(ChatFormatting.UNDERLINE, ChatFormatting.BOLD));
        var overlayOption = new OptionInstance<>(PREFIX + "overlay",
                value -> Tooltip.create(option("overlay." + value.name().toLowerCase(Locale.ROOT) + ".tooltip")),
                (caption, value) -> option("overlay." + value.name().toLowerCase(Locale.ROOT)),
                values(ReflexOverlayMode.values()), config.overlay(), value -> {
                    config.setOverlay(value);
                    config.save();
                });
        var flashOption = OptionInstance.createBoolean(PREFIX + "flash", value -> flashTooltip(), config.flash(), value -> {
            config.setFlash(value);
            config.save();
        });
        list.addSmall(overlayOption, flashOption);
        flash = cycleButton(flashOption);

        benchmark = Button.builder(option("benchmark"), button -> toggleBenchmark()).build();
        if (Util.getPlatform() == Util.OS.WINDOWS) {
            var pcl = OptionInstance.createBoolean(PREFIX + "pcl", this::pclTooltip, config.pcl(), value -> {
                config.setPcl(value);
                config.save();
            });
            list.addSmall(pcl.createButton(options), pcl, benchmark);
        } else {
            list.addBig(benchmark);
        }
        tick();
    }

    private static <T extends Enum<T>> OptionInstance.Enum<T> values(T[] constants) {
        List<T> values = List.of(constants);
        return new OptionInstance.Enum<>(values, Codec.stringResolver(Enum::name,
                name -> values.stream().filter(value -> value.name().equals(name)).findFirst().orElse(null)));
    }

    @SuppressWarnings("unchecked") // OptionsList erases the type of the widget created by this cycle option.
    private <T> CycleButton<T> cycleButton(OptionInstance<T> option) {
        return (CycleButton<T>) list.findOption(option);
    }

    private record State(ReflexController.Status status, int error, ReflexMode mode, boolean vsyncHint,
                         boolean inWorld, boolean busy) {}

    public void tick() {
        lockPresentation();
        var runs = reflex.benchmarks();
        State state = new State(reflex.status(), reflex.failureStatus(), reflex.displayedMode(), vsyncHint(),
                minecraft.level != null, runs.busy());
        if (state.equals(previous)) return;
        previous = state;
        // setValue updates the widget and its tooltip without changing the saved preference.
        mode.setValue(state.mode());
        mode.active = reflex.canChangeMode();
        flash.active = !runs.active();
        flash.setTooltip(flashTooltip());
        benchmark.active = runs.active() || reflex.canStartBenchmark(state.inWorld());
        benchmark.setMessage(option(runs.active() ? "benchmark.cancel" : "benchmark"));
        benchmark.setTooltip(benchmarkTooltip());
    }

    private void lockPresentation() {
        if (backend != null && (previous == null || backend.active || backend.getValue() != PreferredGraphicsApi.VULKAN)) {
            backend.active = false;
            backend.setValue(PreferredGraphicsApi.VULKAN);
            backend.setMessage(CommonComponents.optionNameValue(Component.translatable("options.graphicsApi"), Component.literal("Vulkan")));
            backend.setTooltip(Tooltip.create(option("backend.locked")));
        }
        if (dxgi != null && (previous == null || dxgi.active || dxgi.getValue())) {
            dxgi.active = false;
            dxgi.setValue(false);
            dxgi.setTooltip(Tooltip.create(option("dxgi.locked")));
        }
    }

    private boolean vsyncHint() {
        Options options = minecraft.options;
        return options.enableVsync().get() && options.framerateLimit().get() == Options.UNLIMITED_FRAMERATE_CUTOFF;
    }

    private Tooltip modeTooltip(ReflexMode value) {
        List<Component> lines = new ArrayList<>();
        var status = reflex.status();
        if (status == ReflexController.Status.READY) {
            lines.add(option("mode.tooltip"));
        } else {
            lines.add(option("status." + status.name().toLowerCase(Locale.ROOT), reflex.failureStatus()).withStyle(ChatFormatting.YELLOW));
        }
        if (reflex.canChangeMode()) {
            lines.add(option("mode." + value.name().toLowerCase(Locale.ROOT) + ".tooltip").withStyle(ChatFormatting.GRAY));
            if (vsyncHint()) lines.add(option("mode.vsync").withStyle(ChatFormatting.YELLOW));
        }
        return Tooltip.create(CommonComponents.joinLines(lines));
    }

    private Tooltip flashTooltip() {
        return Tooltip.create(option(reflex.benchmarks().active() ? "flash.locked" : "flash.tooltip"));
    }

    private Tooltip pclTooltip(boolean value) {
        Component description = option("pcl.tooltip");
        if (value == config.startupPcl()) return Tooltip.create(description);
        return Tooltip.create(CommonComponents.joinLines(Component.translatable("options.needsRestart").withStyle(ChatFormatting.RED),
                CommonComponents.EMPTY, description));
    }

    private Tooltip benchmarkTooltip() {
        var runs = reflex.benchmarks();
        if (runs.active()) {
            Component progress = ReflexText.progress(runs.benchmark().progress(System.nanoTime()));
            return Tooltip.create(option("benchmark.paused", progress));
        }
        if (runs.busy()) return Tooltip.create(option("benchmark.saving"));
        return Tooltip.create(option(benchmark.active ? "benchmark.tooltip" : "benchmark.unavailable"));
    }

    private void toggleBenchmark() {
        if (reflex.benchmarks().active()) {
            reflex.benchmarks().cancel("user");
            tick();
            return;
        }
        list.applyUnsavedChanges();
        minecraft.getWindow().changeFullscreenVideoMode();
        if (reflex.startBenchmark(minecraft)) {
            minecraft.gui.setScreen(null);
            minecraft.gui.hud.setOverlayMessage(option("benchmark.started"), false);
        }
    }
}
