package dev.luciora.harness.reflex;

import dev.luciora.bootstrap.LucioraMod;
import dev.luciora.config.ReflexMode;
import dev.luciora.gui.LucioraVideoOptions.GraphicsApiChoice;
import dev.luciora.latency.LatencyController;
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
    private static final String GRAPHICS_API_KEY = "options.graphicsApi";
    private final VideoSettingsScreen screen;
    private final List<AbstractButton> buttons = new ArrayList<>();

    ReflexVideoSmoke(Minecraft mc, LatencyController reflex) {
        screen = new VideoSettingsScreen(mc.gui.screen(), mc, mc.options);
        mc.gui.setScreen(screen);
        screen.tick();
        OptionsList list = screen.children().stream().filter(OptionsList.class::isInstance).map(OptionsList.class::cast).findFirst().orElseThrow();
        for (ContainerEventHandler row : list.children()) {
            for (var child : row.children()) if (child instanceof AbstractButton button) buttons.add(button);
        }
        check(list.findOption(mc.options.preferredGraphicsBackend()) == null && list.findOption(mc.options.preferDXGIPresent()) == null,
                "vanilla presentation options still present");
        var graphics = LucioraMod.config().graphics();
        var backend = (CycleButton<?>) buttonByKey(GRAPHICS_API_KEY);
        var expectedChoice = GraphicsApiChoice.from(graphics.selected(), mc.options.preferredGraphicsBackend().get());
        check(backend.active != graphics.overridden() && backend.getValue() == expectedChoice, "backend selection");
        String tooltip = graphics.overridden() ? "backend.override" : "backend.tooltip";
        check(hasTooltip(backend, "options.luciora.graphics." + tooltip, graphics.active().label()), "backend tooltip");
        var mode = (CycleButton<?>) button("mode");
        check(mode.active == reflex.canChangeMode(), "mode availability");
        if (!reflex.isSupported()) check(mode.getValue() == ReflexMode.OFF, "unavailable mode must display Off");
        if (reflex.status() != LatencyController.Status.READY) {
            check(hasTooltip(mode, "options.luciora.latency.status." + reflex.status().name().toLowerCase(Locale.ROOT),
                    reflex.failureStatus()), "mode diagnostic: " + reflex.status());
        }
        check(button("flash").active && button("overlay").active, "telemetry availability");
        check(!mc.options.isRestartRequiredToApplyVideoSettings(), "spurious restart warning");
        if (mc.level == null) {
            list.setScrollAmount(list.maxScrollAmount() / 2.0);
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
            check(hasTooltip(button("mode"), "options.luciora.latency.mode.vsync"), "missing VSync hint");
            options.framerateLimit().set(120);
            screen.tick();
            check(!hasTooltip(button("mode"), "options.luciora.latency.mode.vsync"), "stale VSync hint");
        } finally {
            options.enableVsync().set(vsync);
            options.framerateLimit().set(limit);
            screen.tick();
        }
    }

    private AbstractButton button(String suffix) {
        return buttonByKey("options.luciora.latency." + suffix);
    }

    private AbstractButton buttonByKey(String key) {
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

    void press(String suffix) {
        pressKey("options.luciora.latency." + suffix);
    }

    private void pressKey(String key) {
        check(buttonByKey(key).keyPressed(new KeyEvent(40, 0, 0, false)), "disabled button: " + key);
    }

    void togglePcl(Minecraft mc, boolean restart) {
        if (Util.getPlatform() != Util.OS.WINDOWS) return;
        press("pcl");
        checkRestart(mc, "options.luciora.latency.pcl", restart);
    }

    void verifyBackend(Minecraft mc) {
        var config = LucioraMod.config();
        var graphics = config.graphics();
        if (graphics.overridden()) return;
        var active = graphics.active();
        var preference = mc.options.preferredGraphicsBackend().get();
        boolean dxgi = mc.options.preferDXGIPresent().get();
        int choices = GraphicsApiChoice.values().length;
        try {
            for (int i = 1; i < choices; i++) {
                pressKey(GRAPHICS_API_KEY);
                checkRestart(mc, GRAPHICS_API_KEY, true);
                check(graphics.active() == active && mc.windowSurface().isDXGI() == active.usesDxgi(),
                        "backend changed before restart");
            }
            pressKey(GRAPHICS_API_KEY);
            checkRestart(mc, GRAPHICS_API_KEY, false);
            check(graphics.selected() == active, "did not return to active backend");
            check(preference == mc.options.preferredGraphicsBackend().get() && dxgi == mc.options.preferDXGIPresent().get(),
                    "vanilla preference changed");
        } finally {
            if (graphics.selected() != active) {
                graphics.select(active);
                config.save();
            }
            if (mc.options.preferredGraphicsBackend().get() != preference) {
                mc.options.preferredGraphicsBackend().set(preference);
                mc.options.save();
            }
        }
    }

    private void checkRestart(Minecraft mc, String key, boolean restart) {
        screen.tick();
        boolean banner = screen.children().stream().anyMatch(child -> child instanceof StringWidget text && text.isVisible()
                && text.getMessage().getString().equals(Component.translatable("options.restartRequired").getString()));
        check(mc.options.isRestartRequiredToApplyVideoSettings() == restart && banner == restart, key + " restart banner");
        check(hasTooltip(buttonByKey(key), "options.needsRestart") == restart, key + " restart tooltip");
    }

    private static void check(boolean condition, String message) {
        if (!condition) throw new IllegalStateException(message);
    }
}
