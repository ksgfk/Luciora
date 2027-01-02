package dev.luciora.harness.reflex;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.device.GpuSurface;
import dev.luciora.bootstrap.LucioraMod;
import dev.luciora.config.LatencyOverlayMode;
import dev.luciora.config.ReflexMode;
import dev.luciora.harness.LucioraHarness;
import dev.luciora.harness.TextureSmoke;
import dev.luciora.latency.LatencyController;
import dev.luciora.latency.LatencySample.Metric;
import dev.luciora.rhi.LucioraGpuSurface;
import java.util.Objects;
import net.minecraft.client.Minecraft;
import net.minecraft.client.Screenshot;
import net.minecraft.client.gui.screens.LevelLoadingScreen;
import net.minecraft.client.gui.screens.TitleScreen;
import net.minecraft.client.gui.screens.options.OptionsScreen;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.network.chat.Component;
import org.lwjgl.sdl.SDLVideo;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

public final class ReflexSmokeTest {
    private static final Logger LOGGER = LoggerFactory.getLogger("LucioraHarness");
    private static final long LOAD_TIMEOUT_NS = 90_000_000_000L;
    private static final long RUN_TIMEOUT_NS = 120_000_000_000L;
    private static final long STEP_INTERVAL_NS = 5_000_000_000L;

    private final LatencyController reflex;
    private final LucioraHarness.ResultSink sink;
    private long started;
    private long loaded;
    private int step;
    private boolean smokeFlash;
    private boolean captureFlash;
    private boolean readbackDone;
    private long surfaceGeneration;
    private boolean captured;
    private boolean restored;
    private boolean done;
    private ReflexMode savedMode;
    private LatencyOverlayMode savedOverlay;
    private boolean savedPcl;
    private String savedLanguage;
    private String savedHeader;
    private ReflexVideoSmoke video;
    private boolean menuTest;
    private boolean savedFlash;
    private boolean savedDebug;
    private boolean savedVsync;
    private boolean savedFullscreen;
    private int savedLimit;
    private int savedWidth;
    private int savedHeight;

    public ReflexSmokeTest(LatencyController reflex, LucioraHarness.ResultSink sink) {
        this.reflex = Objects.requireNonNull(reflex, "reflex");
        this.sink = sink;
    }

    public void beforePoll(Minecraft mc) {
        if (done) return;
        if (captureFlash) {
            Screenshot.grab(mc, false);
            RenderSystem.queueFencedTask(() -> readbackDone = true);
            captureFlash = false;
        }
        long now = System.nanoTime();
        if (started == 0) started = now;
        if (loaded == 0 && now - started > LOAD_TIMEOUT_NS) {
            finish(mc, false, "timeout waiting for world load");
            return;
        }
        if (loaded != 0 && now - loaded > RUN_TIMEOUT_NS) {
            finish(mc, false, "timeout during smoke step " + step);
            return;
        }
        if ((!menuTest && mc.level == null) || !mc.isGameLoadFinished() || mc.gui.overlay() != null) return;
        if (loaded == 0) {
            if (mc.player == null || mc.gui.screen() instanceof LevelLoadingScreen) return;
            if (!(mc.windowSurface() instanceof LucioraGpuSurface surface) || surface.surfaceHandle() == 0) {
                throw new IllegalStateException("Native Win32 surface is missing");
            }
            if (reflex.frames() != null) surfaceGeneration = reflex.frames().generation();
            loaded = now;
            captureState(mc);
            TextureSmoke.verify(mc);
        }
        if (now - loaded < STEP_INTERVAL_NS * (step + 1)) return;
        logStats(now);
        switch (step++) {
            case 0 -> {
                video = new ReflexVideoSmoke(mc, reflex);
                video.verifyBackend(mc);
                video.verifyVsyncHint(mc.options);
                video.togglePcl(mc, true);
            }
            case 1 -> {
                Screenshot.grab(mc, false);
                video.togglePcl(mc, false);
                if (reflex.canChangeMode()) video.select("mode", ReflexMode.OFF);
                video.select("overlay", LatencyOverlayMode.STATS);
                video.select("flash", true);
                mc.debugEntries.setOverlayVisible(false);
                mc.gui.setScreen(null);
            }
            case 2 -> {
                Screenshot.grab(mc, false);
                video = new ReflexVideoSmoke(mc, reflex);
            }
            case 3 -> {
                if (reflex.canChangeMode()) video.select("mode", ReflexMode.ON);
                video.select("overlay", LatencyOverlayMode.CHART);
                mc.gui.setScreen(null);
                mc.debugEntries.setOverlayVisible(true);
                mc.getFramerateLimitTracker().setFramerateLimit(60);
            }
            case 4 -> {
                Screenshot.grab(mc, false);
                smokeFlash = true;
                video = new ReflexVideoSmoke(mc, reflex);
                if (reflex.canChangeMode()) video.select("mode", ReflexMode.ON_BOOST);
                mc.gui.setScreen(null);
                mc.getFramerateLimitTracker().setFramerateLimit(144);
                if (reflex.frames() == null || !reflex.frames().active()) afterBegin(mc);
            }
            case 5 -> {
                if (!readbackDone) throw new IllegalStateException("Screenshot fence did not retire");
                mc.debugEntries.setOverlayVisible(false);
                mc.getWindow().setWindowed(1080, 640);
                mc.getFramerateLimitTracker().setFramerateLimit(240);
            }
            case 6 -> {
                Screenshot.grab(mc, false);
                mc.options.enableVsync().set(!savedVsync);
                mc.getFramerateLimitTracker().setFramerateLimit(30);
            }
            case 7 -> {
                var mode = mc.windowSurface().currentConfiguration().orElseThrow().presentMode();
                if ((mode == GpuSurface.PresentMode.FIFO) == savedVsync) throw new IllegalStateException("VSync did not change");
                mc.options.enableVsync().set(savedVsync);
                mc.getFramerateLimitTracker().setFramerateLimit(savedLimit);
                mc.options.fullscreen().set(!savedFullscreen);
            }
            case 8 -> mc.options.fullscreen().set(savedFullscreen);
            case 9 -> SDLVideo.SDL_MinimizeWindow(mc.getWindow().handle());
            case 10 -> {
                if (!mc.getWindow().isIconified()) throw new IllegalStateException("Window did not minimize");
                SDLVideo.SDL_RestoreWindow(mc.getWindow().handle());
            }
            case 11 -> {
                if (mc.getWindow().isIconified()) throw new IllegalStateException("Window did not restore");
                reflex.config().setMode(ReflexMode.OFF);
                mc.getLanguageManager().setSelected("zh_cn".equals(savedLanguage) ? "en_us" : "zh_cn");
                mc.reloadResourcePacks();
            }
            case 12 -> {
                TextureSmoke.verify(mc);
                if (savedHeader.equals(Component.translatable("options.luciora.latency.header").getString())) {
                    throw new IllegalStateException("Latency header did not change language");
                }
                Screenshot.grab(mc, false);
                menuTest = true;
                mc.disconnectFromWorld(ClientLevel.DEFAULT_QUIT_MESSAGE);
                if (!(mc.gui.screen() instanceof TitleScreen)) throw new IllegalStateException("Expected title after disconnect");
                mc.gui.setScreen(new OptionsScreen(mc.gui.screen(), mc.options));
                video = new ReflexVideoSmoke(mc, reflex);
                LOGGER.info("Opened scrolled video settings from the title screen");
            }
            case 13 -> {
                mc.gui.screen().onClose();
                if (!(mc.gui.screen() instanceof OptionsScreen)) throw new IllegalStateException("Expected options screen");
                LOGGER.info("Returned to options");
            }
            case 14 -> {
                mc.gui.screen().onClose();
                if (!(mc.gui.screen() instanceof TitleScreen)) throw new IllegalStateException("Expected title screen");
                LOGGER.info("Returned to title panorama");
            }
            default -> {
                Screenshot.grab(mc, false);
                finish(mc, true, "completed " + (step - 1) + " smoke steps");
            }
        }
    }

    public void afterBegin(Minecraft mc) {
        if (done || !smokeFlash) return;
        reflex.click();
        if (!reflex.flashing()) throw new IllegalStateException("Click did not trigger flash");
        captureFlash = true;
        smokeFlash = false;
    }

    public void onStopping(Minecraft mc) {
        restoreState(mc);
        if (!done) {
            done = true;
            sink.fail(mc, "stopped at smoke step " + step);
        }
    }

    private void captureState(Minecraft mc) {
        savedMode = reflex.config().mode();
        savedOverlay = reflex.config().overlay();
        savedPcl = reflex.config().pcl();
        savedLanguage = mc.getLanguageManager().getSelected();
        savedHeader = Component.translatable("options.luciora.latency.header").getString();
        savedFlash = reflex.config().flash();
        savedDebug = mc.debugEntries.isOverlayVisible();
        savedVsync = mc.options.enableVsync().get();
        savedFullscreen = mc.options.fullscreen().get();
        savedLimit = mc.getFramerateLimitTracker().getFramerateLimit();
        savedWidth = mc.getWindow().getWidth();
        savedHeight = mc.getWindow().getHeight();
        captured = true;
    }

    private void restoreState(Minecraft mc) {
        smokeFlash = false;
        captureFlash = false;
        if (!captured || restored) return;
        restored = true;
        reflex.config().setMode(savedMode);
        reflex.config().setOverlay(savedOverlay);
        reflex.config().setFlash(savedFlash);
        reflex.config().setPcl(savedPcl);
        LucioraMod.config().save();
        if (mc == null) return;
        mc.getLanguageManager().setSelected(savedLanguage);
        mc.debugEntries.setOverlayVisible(savedDebug);
        mc.options.enableVsync().set(savedVsync);
        mc.getFramerateLimitTracker().setFramerateLimit(savedLimit);
        mc.options.fullscreen().set(savedFullscreen);
        if (mc.getWindow().isIconified()) SDLVideo.SDL_RestoreWindow(mc.getWindow().handle());
        if (!savedFullscreen && savedWidth > 0 && savedHeight > 0
                && (mc.getWindow().getWidth() != savedWidth || mc.getWindow().getHeight() != savedHeight)) {
            mc.getWindow().setWindowed(savedWidth, savedHeight);
        }
    }

    private void finish(Minecraft mc, boolean passed, String detail) {
        if (done) return;
        done = true;
        restoreState(mc);
        if (passed) sink.pass(mc, detail);
        else sink.fail(mc, detail);
        mc.stop();
    }

    private void logStats(long now) {
        var frames = reflex.frames();
        if (frames == null || reflex.status() == LatencyController.Status.UNSUPPORTED) return;
        if (!frames.active() || frames.applied() == null || frames.generation() != surfaceGeneration) {
            throw new IllegalStateException("Unexpected Reflex surface transition: " + reflex.status());
        }
        var snapshot = frames.samples().snapshot(now - 4_000_000_000L, frames.generation(), frames.applied().ordinal(), frames.interval());
        ReflexMode expected = switch (step) {
            case 2 -> ReflexMode.OFF;
            case 4 -> ReflexMode.ON;
            case 5 -> ReflexMode.ON_BOOST;
            default -> null;
        };
        if (expected != null && (frames.applied() != expected || frames.fallback() || snapshot.get(Metric.INPUT_TO_GPU).count() == 0)) {
            throw new IllegalStateException("Missing " + expected + " telemetry, applied " + frames.applied() + ", status " + reflex.status());
        }
        LOGGER.info("Smoke {} ({} us): {} frames, {} timeouts; input {}, frame {}, queue {}, GPU {}, interval {}", frames.applied(), frames.interval(),
                snapshot.frames(), frames.timeouts(), snapshot.get(Metric.INPUT_TO_GPU), snapshot.get(Metric.FRAME_TO_GPU), snapshot.get(Metric.QUEUE),
                snapshot.get(Metric.GPU), snapshot.get(Metric.FRAME_INTERVAL));
    }
}
