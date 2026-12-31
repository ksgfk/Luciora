package dev.luciora.client.reflex;

import com.mojang.blaze3d.platform.FramerateLimitTracker.FramerateThrottleReason;
import com.mojang.renderpearl.backend.vulkan.VulkanDevice;
import dev.luciora.bridge.LatencyDriver;
import dev.luciora.bridge.RuntimeBridge;
import dev.luciora.bridge.RuntimeLayouts;
import dev.luciora.client.config.ReflexConfig;
import dev.luciora.diagnostics.LatencyBenchmark;
import dev.luciora.diagnostics.LatencySample.Metric;
import java.io.IOException;
import java.nio.file.Path;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionException;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.Minecraft;
import net.minecraft.client.Screenshot;
import net.minecraft.network.chat.Component;
import org.lwjgl.sdl.SDLVideo;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

public final class ReflexClient {
    public static final ReflexConfig CONFIG = new ReflexConfig();
    private static final Logger LOGGER = LoggerFactory.getLogger("Luciora");
    private static VulkanDevice owner;
    private static RuntimeBridge runtime;
    private static ReflexFrameController frames;
    private static long activeChain;
    private static long flashUntil;
    private static int revision;
    private static final boolean SMOKE = Boolean.getBoolean("luciora.smoke") && FabricLoader.getInstance().isDevelopmentEnvironment();
    private static long started;
    private static long loaded;
    private static int step;
    private static final boolean AUTO = Boolean.getBoolean("luciora.benchmark") && FabricLoader.getInstance().isDevelopmentEnvironment();
    private static final ReflexMode[] MODES = ReflexMode.values();
    private static LatencyBenchmark benchmark;
    private static LatencyBenchmark.Result lastResult;
    private static CompletableFuture<LatencyBenchmark.Result> export;
    private static boolean autoStarted;
    private static int smokeLimit;
    private static boolean smokeVsync;
    private static boolean smokeFlash;
    private static boolean captureFlash;
    private static boolean smokeFullscreen;

    private ReflexClient() {}

    public static void open(VulkanDevice device, RuntimeLayouts.Device descriptor) {
        if (owner != null) return;
        try {
            runtime = new RuntimeBridge();
            int result = runtime.open(descriptor);
            if (result != LatencyDriver.OK) throw new IllegalStateException("Runtime status " + result);
            revision = VulkanReflex.revision(device.vkDevice().getPhysicalDevice());
            if (runtime.available()) frames = new ReflexFrameController(runtime);
            owner = device;
            LOGGER.info("Borrowed Vulkan device: {}, NV_low_latency2 revision {}, Reflex available: {}",
                    device.getDeviceInfo().name(), revision, frames != null);
        } catch (Exception | LinkageError failure) {
            if (runtime != null) runtime.close();
            runtime = null;
            frames = null;
            LOGGER.warn("Runtime unavailable, keeping vanilla pacing", failure);
        }
    }

    public static boolean canAttach(VulkanDevice device) {
        return device == owner && frames != null && !frames.lost() && activeChain == 0;
    }

    public static void attach(long handle) {
        frames.attach(handle);
        activeChain = handle;
        LOGGER.info("Reflex swapchain generation {} ready; requested mode {}", frames.generation(), CONFIG.mode);
    }

    public static void detach(long handle) {
        if (handle != activeChain || handle == 0) return;
        if (benchmark != null) cancelBenchmark("swapchain changed");
        lastResult = null;
        frames.detach(handle);
        activeChain = 0;
    }

    public static void close(VulkanDevice device) {
        if (owner != device) return;
        detach(activeChain);
        frames = null;
        owner = null;
        runtime.close();
        runtime = null;
        if (export != null) export.handle((result, failure) -> null).join();
        LOGGER.info("Released borrowed Vulkan device");
    }

    public static ReflexFrameController frames() { return frames; }
    public static int revision() { return revision; }

    public static void poll(Minecraft minecraft, boolean normal) {
        if (normal && captureFlash) {
            Screenshot.grab(minecraft, false);
            captureFlash = false;
        }
        if (normal && SMOKE) smoke(minecraft);
        if (normal && (AUTO || benchmark != null || export != null)) updateBenchmark(minecraft);
        if (frames == null || minecraft.windowSurface().isAcquired()) return;
        frames.cancel();
        begin(minecraft, true);
        if (SMOKE && smokeFlash) {
            click();
            captureFlash = true;
            smokeFlash = false;
        }
    }

    public static void begin(Minecraft minecraft, boolean input) {
        if (frames == null || !frames.active()) return;
        var tracker = minecraft.getFramerateLimitTracker();
        FramerateThrottleReason reason = tracker.getThrottleReason();
        ReflexMode mode = CONFIG.mode;
        if (tracker.isHeavilyThrottled()) mode = ReflexMode.OFF;
        else if (benchmark != null) mode = MODES[benchmark.mode(System.nanoTime())];
        else if (reason != FramerateThrottleReason.NONE && mode == ReflexMode.ON_BOOST) mode = ReflexMode.ON;
        frames.begin(mode, tracker.getFramerateLimit(), input);
    }

    public static void click() {
        if (frames != null) frames.click();
        if (CONFIG.flash) flashUntil = System.nanoTime() + 80_000_000L;
    }

    public static boolean flashing() { return System.nanoTime() < flashUntil; }

    public static LatencyBenchmark.Result result() { return lastResult; }
    public static LatencyBenchmark benchmark() { return benchmark; }

    public static String toggleBenchmark(Minecraft mc) {
        if (benchmark != null) {
            cancelBenchmark("user");
            return "Benchmark cancelled";
        }
        if (export != null) return "Saving benchmark";
        if (mc.level == null || frames == null || !frames.active()) return "Benchmark requires an active Reflex swapchain in a world";
        benchmark = new LatencyBenchmark(System.nanoTime(), frames.generation(), frames.samples().newest(),
                mc.options.framerateLimit().get(), mc.options.enableVsync().get(), mc.getWindow().getWidth(), mc.getWindow().getHeight(), revision);
        lastResult = null;
        LOGGER.info("Reflex benchmark started at {}x{}, FPS setting {}, VSync {}", mc.getWindow().getWidth(), mc.getWindow().getHeight(),
                mc.options.framerateLimit().get(), mc.options.enableVsync().get());
        return "Reflex benchmark started (318 s)";
    }

    private static void cancelBenchmark(String reason) {
        LOGGER.warn("Reflex benchmark cancelled: {}", reason);
        benchmark = null;
    }

    private static void updateBenchmark(Minecraft mc) {
        long now = System.nanoTime();
        if (AUTO && !autoStarted) {
            if (started == 0) started = now;
            if (now - started > 90_000_000_000L) {
                LOGGER.error("Automatic benchmark could not enter world");
                mc.stop();
                return;
            }
            if (mc.level == null || !mc.isGameLoadFinished() || mc.gui.overlay() != null || mc.gui.screen() != null) return;
            if (loaded == 0) loaded = now;
            if (now - loaded < 5_000_000_000L) return;
            autoStarted = true;
            LOGGER.info("{}", toggleBenchmark(mc));
        }
        if (benchmark != null) {
            if (!frames.active() || mc.level == null || mc.gui.screen() != null || mc.gui.overlay() != null || mc.getWindow().isIconified()
                    || !benchmark.matches(frames.generation(), mc.options.framerateLimit().get(), mc.options.enableVsync().get(),
                    mc.getWindow().getWidth(), mc.getWindow().getHeight())) {
                cancelBenchmark("render conditions changed");
            } else {
                // Keep MC's AFK limiter from silently changing the target during stationary runs.
                mc.getFramerateLimitTracker().onInputReceived();
                if (benchmark.capture(now, frames.samples())) {
                    LatencyBenchmark run = benchmark;
                    benchmark = null;
                    Path dir = mc.gameDirectory.toPath().resolve("benchmarks/reflex-" + System.currentTimeMillis());
                    export = CompletableFuture.supplyAsync(() -> {
                        try {
                            return run.export(dir);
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
                LOGGER.info("{}; {}", lastResult.summary(), lastResult.directory());
                mc.gui.hud.setOverlayMessage(Component.literal(lastResult.summary()), false);
            } catch (CompletionException failure) {
                LOGGER.error("Failed to save Reflex benchmark", failure);
            }
            export = null;
        }
        if (AUTO && benchmark == null && export == null) mc.stop();
    }

    private static void smoke(Minecraft mc) {
        long now = System.nanoTime();
        if (started == 0) started = now;
        if (now - started > 90_000_000_000L) {
            LOGGER.warn("Reflex smoke timeout");
            mc.stop();
            return;
        }
        if (mc.level == null || !mc.isGameLoadFinished() || mc.gui.overlay() != null) return;
        if (loaded == 0) {
            loaded = now;
            smokeVsync = mc.options.enableVsync().get();
            smokeFullscreen = mc.options.fullscreen().get();
            smokeLimit = mc.getFramerateLimitTracker().getFramerateLimit();
        }
        if (now - loaded < 5_000_000_000L * (step + 1)) return;
        if (frames != null && frames.applied() != null) {
            var snapshot = frames.samples().snapshot(now - 4_000_000_000L, frames.generation(), frames.applied().ordinal(), frames.interval());
            LOGGER.info("Smoke {} ({} us): {} frames, {} timeouts; input {}, frame {}, queue {}, GPU {}, interval {}", frames.applied(), frames.interval(),
                    snapshot.frames(), frames.timeouts(), snapshot.get(Metric.INPUT_TO_GPU), snapshot.get(Metric.FRAME_TO_GPU), snapshot.get(Metric.QUEUE),
                    snapshot.get(Metric.GPU), snapshot.get(Metric.FRAME_INTERVAL));
        }
        switch (step++) {
            case 0 -> {
                CONFIG.mode = ReflexMode.ON;
                CONFIG.chart = true;
                CONFIG.flash = true;
                mc.debugEntries.setOverlayVisible(true);
                mc.getFramerateLimitTracker().setFramerateLimit(60);
            }
            case 1 -> {
                Screenshot.grab(mc, false);
                smokeFlash = true;
                CONFIG.mode = ReflexMode.ON_BOOST;
                mc.getFramerateLimitTracker().setFramerateLimit(144);
            }
            case 2 -> {
                mc.debugEntries.setOverlayVisible(false);
                mc.getWindow().setWindowed(1080, 640);
                mc.getFramerateLimitTracker().setFramerateLimit(240);
            }
            case 3 -> {
                Screenshot.grab(mc, false);
                mc.options.enableVsync().set(!smokeVsync);
                mc.getFramerateLimitTracker().setFramerateLimit(30);
            }
            case 4 -> {
                mc.options.enableVsync().set(smokeVsync);
                mc.getFramerateLimitTracker().setFramerateLimit(smokeLimit);
                mc.options.fullscreen().set(!smokeFullscreen);
            }
            case 5 -> mc.options.fullscreen().set(smokeFullscreen);
            case 6 -> SDLVideo.SDL_MinimizeWindow(mc.getWindow().handle());
            case 7 -> SDLVideo.SDL_RestoreWindow(mc.getWindow().handle());
            case 8 -> {
                CONFIG.mode = ReflexMode.OFF;
                mc.reloadResourcePacks();
            }
            default -> mc.stop();
        }
    }
}
