package dev.luciora.client.benchmark;

import dev.luciora.bridge.GraphicsBackend;
import dev.luciora.client.reflex.ReflexFrameController;
import dev.luciora.client.reflex.ReflexMode;
import dev.luciora.diagnostics.LatencyBenchmark;
import java.io.IOException;
import java.nio.file.Path;
import java.util.Locale;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionException;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.screens.PauseScreen;
import net.minecraft.client.gui.screens.options.OptionsScreen;
import net.minecraft.client.gui.screens.options.VideoSettingsScreen;
import net.minecraft.network.chat.Component;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

public final class ReflexBenchmarkController {
    private static final Logger LOGGER = LoggerFactory.getLogger("Luciora");
    private static final ReflexMode[] MODES = ReflexMode.values();
    private final GraphicsBackend backend;
    private LatencyBenchmark benchmark;
    private LatencyBenchmark.Result lastResult;
    private CompletableFuture<LatencyBenchmark.Result> export;
    private String lastError;

    public ReflexBenchmarkController(GraphicsBackend backend) {
        this.backend = backend;
    }

    public LatencyBenchmark.Result result() { return lastResult; }
    public LatencyBenchmark benchmark() { return benchmark; }
    public boolean active() { return benchmark != null; }
    public boolean busy() { return benchmark != null || export != null; }
    public String lastError() { return lastError; }

    public ReflexMode mode(long now) {
        return MODES[benchmark.mode(now)];
    }

    public void start(ReflexFrameController frames, int limit, boolean vsync, int width, int height) {
        if (busy() || !frames.active() || frames.fallback()) throw new IllegalStateException("Reflex benchmark is not available");
        benchmark = new LatencyBenchmark(System.nanoTime(), frames.generation(), frames.samples().newest(),
                limit, vsync, width, height);
        lastResult = null;
        lastError = null;
        LOGGER.info("Reflex benchmark started on {} at {}x{}, FPS setting {}, VSync {}", backend.displayName(), width, height, limit, vsync);
    }

    public void cancel(String reason) {
        if (benchmark == null) return;
        LOGGER.info("Reflex benchmark cancelled: {}", reason);
        benchmark = null;
        lastError = reason;
    }

    public void onSwapchainChanged() {
        cancel("swapchain changed");
        lastResult = null;
    }

    public void awaitExport() {
        if (export == null) return;
        Throwable failed = null;
        try {
            failed = export.handle((result, failure) -> failure).join();
        } finally {
            export = null;
        }
        if (failed != null) {
            lastError = "export failed";
            LOGGER.error("Failed to save Reflex benchmark", failed);
        }
    }

    public void update(Minecraft mc, ReflexFrameController frames) {
        if (benchmark == null && export == null) return;
        long now = System.nanoTime();
        if (benchmark != null) {
            var screen = mc.gui.screen();
            boolean settings = screen instanceof PauseScreen || screen instanceof OptionsScreen || screen instanceof VideoSettingsScreen;
            if (frames == null || !frames.active() || mc.level == null || (screen != null && !settings) || mc.gui.overlay() != null
                    || mc.getWindow().isIconified()
                    || !benchmark.matches(frames.generation(), mc.options.framerateLimit().get(), mc.options.enableVsync().get(),
                    mc.getWindow().getWidth(), mc.getWindow().getHeight())) {
                cancel("render conditions changed");
                mc.gui.hud.setOverlayMessage(Component.translatable("hud.luciora.reflex.cancelled"), false);
            } else if (settings) {
                benchmark.pause(now, frames.samples());
            } else {
                benchmark.resume(now, frames.samples());
                // Keep MC's AFK limiter from silently changing the target during stationary runs.
                mc.getFramerateLimitTracker().onInputReceived();
                if (benchmark.capture(now, frames.samples())) {
                    LatencyBenchmark run = benchmark;
                    benchmark = null;
                    Path dir = mc.gameDirectory.toPath().resolve("benchmarks/reflex-" + System.currentTimeMillis());
                    export = CompletableFuture.supplyAsync(() -> {
                        try {
                            return run.export(dir, backend.name());
                        } catch (IOException failure) {
                            throw new CompletionException(failure);
                        }
                    });
                }
            }
        }
        if (export != null && export.isDone()) {
            try {
                lastResult = export.join();
                lastError = null;
                LOGGER.info("{}; {}", lastResult.summary(), lastResult.directory());
                mc.gui.hud.setOverlayMessage(Component.translatable("hud.luciora.reflex.result",
                        display(lastResult.offMs()), display(lastResult.onMs()), display(lastResult.boostMs())), false);
            } catch (CompletionException failure) {
                lastError = "export failed";
                LOGGER.error("Failed to save Reflex benchmark", failure);
                mc.gui.hud.setOverlayMessage(Component.translatable("hud.luciora.reflex.export_failed"), false);
            }
            export = null;
        }
    }

    private static String display(double value) {
        return Double.isFinite(value) ? String.format(Locale.ROOT, "%.2f", value) : "—";
    }
}
