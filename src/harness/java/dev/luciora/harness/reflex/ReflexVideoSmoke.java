package dev.luciora.harness.reflex;

import dev.luciora.client.LucioraClientMod;
import dev.luciora.client.reflex.ReflexController;
import dev.luciora.client.reflex.ReflexMode;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import net.minecraft.client.Minecraft;
import net.minecraft.client.Options;
import net.minecraft.client.gui.components.AbstractButton;
import net.minecraft.client.gui.components.CycleButton;
import net.minecraft.client.gui.components.OptionsList;
import net.minecraft.client.gui.components.StringWidget;
import net.minecraft.client.gui.components.events.ContainerEventHandler;
import net.minecraft.client.gui.narration.NarrationTrigger;
import net.minecraft.client.gui.narration.ScreenNarrationCollector;
import net.minecraft.client.gui.screens.options.VideoSettingsScreen;
import net.minecraft.client.input.KeyEvent;
import net.minecraft.network.chat.Component;
import net.minecraft.util.Util;

/** Exercise the injected screen and vanilla buttons, including their real change listeners. */
final class ReflexVideoSmoke {
    private final VideoSettingsScreen screen;
    private final List<AbstractButton> buttons = new ArrayList<>();

    ReflexVideoSmoke(Minecraft mc, ReflexController reflex) {
        screen = new VideoSettingsScreen(mc.gui.screen(), mc, mc.options);
        mc.gui.setScreen(screen);
        screen.tick();
        OptionsList list = screen.children().stream().filter(OptionsList.class::isInstance).map(OptionsList.class::cast).findFirst().orElseThrow();
        for (ContainerEventHandler row : list.children()) {
            for (var child : row.children()) if (child instanceof AbstractButton button) buttons.add(button);
        }
        check(list.findOption(mc.options.preferredGraphicsBackend()) == null && list.findOption(mc.options.preferDXGIPresent()) == null,
                "vanilla presentation options still present");
        var graphics = LucioraClientMod.client().config().graphics();
        var backend = (CycleButton<?>) button("backend");
        check(backend.active != graphics.overridden() && backend.getValue() == graphics.selected(), "backend selection");
        String tooltip = graphics.overridden() ? "backend.override" : "backend.tooltip";
        check(hasTooltip(backend, "options.luciora.reflex." + tooltip, graphics.active().displayName()), "backend tooltip");
        boolean running = reflex.benchmarks().active();
        var mode = (CycleButton<?>) button("mode");
        check(mode.active == reflex.canChangeMode(), "mode availability");
        if (!reflex.isSupported()) check(mode.getValue() == ReflexMode.OFF, "unavailable mode must display Off");
        if (reflex.status() != ReflexController.Status.READY) {
            check(hasTooltip(mode, "options.luciora.reflex.status." + reflex.status().name().toLowerCase(Locale.ROOT),
                    reflex.failureStatus()), "mode diagnostic: " + reflex.status());
        }
        check(button("flash").active != running && button("overlay").active, "telemetry availability");
        check(button(running ? "benchmark.cancel" : "benchmark").active == (running || reflex.canStartBenchmark(mc.level != null)),
                "benchmark availability");
        check(!mc.options.isRestartRequiredToApplyVideoSettings(), "spurious restart warning");
        if (mc.level == null) {
            check(hasTooltip(button("benchmark"), "options.luciora.reflex.benchmark.unavailable"), "main menu benchmark tooltip");
            list.setScrollAmount(Math.max(0, 285 - list.getHeight()));
        }
    }

    private static boolean hasTooltip(AbstractButton button, String key, Object... arguments) {
        var narration = new ScreenNarrationCollector();
        narration.update(button::updateNarration, NarrationTrigger.KEYBOARD);
        return narration.collectNarrationText(true).contains(Component.translatable(key, arguments).getString());
    }

    void verifyVsyncHint(Options options) {
        if (!button("mode").active) return;
        int limit = options.framerateLimit().get();
        boolean vsync = options.enableVsync().get();
        try {
            options.enableVsync().set(true);
            options.framerateLimit().set(Options.UNLIMITED_FRAMERATE_CUTOFF);
            screen.tick();
            check(hasTooltip(button("mode"), "options.luciora.reflex.mode.vsync"), "missing VSync hint");
            options.framerateLimit().set(120);
            screen.tick();
            check(!hasTooltip(button("mode"), "options.luciora.reflex.mode.vsync"), "stale VSync hint");
        } finally {
            options.enableVsync().set(vsync);
            options.framerateLimit().set(limit);
            screen.tick();
        }
    }

    private AbstractButton button(String suffix) {
        String key = "options.luciora.reflex." + suffix;
        String label = Component.translatable(key).getString();
        check(!label.equals(key), "missing translation: " + key);
        return buttons.stream().filter(button -> button.getMessage().getString().contains(label)).findFirst()
                .orElseThrow(() -> new IllegalStateException("Missing button: " + key));
    }

    void select(String key, Object value) {
        var cycle = (CycleButton<?>) button(key);
        for (int i = 0; i < 3 && !cycle.getValue().equals(value); i++) press(key);
        check(cycle.getValue().equals(value), "cannot select " + key + ": " + value);
    }

    void press(String key) {
        check(button(key).keyPressed(new KeyEvent(40, 0, 0, false)), "disabled button: " + key);
    }

    void togglePcl(Minecraft mc, boolean restart) {
        if (Util.getPlatform() != Util.OS.WINDOWS) return;
        press("pcl");
        checkRestart(mc, "pcl", restart);
    }

    void verifyBackend(Minecraft mc) {
        var config = LucioraClientMod.client().config();
        var graphics = config.graphics();
        if (graphics.overridden()) return;
        var active = graphics.active();
        var preference = mc.options.preferredGraphicsBackend().get();
        boolean dxgi = mc.options.preferDXGIPresent().get();
        try {
            press("backend");
            checkRestart(mc, "backend", true);
            check(graphics.selected() != active && graphics.active() == active && mc.windowSurface().isDXGI() == active.usesDxgi(),
                    "backend changed before restart");
            press("backend");
            checkRestart(mc, "backend", false);
            check(preference == mc.options.preferredGraphicsBackend().get() && dxgi == mc.options.preferDXGIPresent().get(), "vanilla preference changed");
        } finally {
            if (graphics.selected() != active) {
                graphics.select(active);
                config.save();
            }
        }
    }

    private void checkRestart(Minecraft mc, String key, boolean restart) {
        screen.tick();
        boolean banner = screen.children().stream().anyMatch(child -> child instanceof StringWidget text && text.isVisible()
                && text.getMessage().getString().equals(Component.translatable("options.restartRequired").getString()));
        check(mc.options.isRestartRequiredToApplyVideoSettings() == restart && banner == restart, key + " restart banner");
        check(hasTooltip(button(key), "options.needsRestart") == restart, key + " restart tooltip");
    }

    private static void check(boolean condition, String message) {
        if (!condition) throw new IllegalStateException(message);
    }
}
