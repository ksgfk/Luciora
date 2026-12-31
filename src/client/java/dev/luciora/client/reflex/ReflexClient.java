package dev.luciora.client.reflex;

import com.mojang.blaze3d.platform.FramerateLimitTracker.FramerateThrottleReason;
import com.mojang.renderpearl.backend.vulkan.VulkanDevice;
import dev.luciora.bridge.LatencyDriver;
import dev.luciora.bridge.RuntimeBridge;
import dev.luciora.bridge.RuntimeLayouts;
import dev.luciora.client.config.ReflexConfig;
import dev.luciora.diagnostics.LatencySample.Metric;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.Minecraft;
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
        LOGGER.info("Released borrowed Vulkan device");
    }

    public static ReflexFrameController frames() { return frames; }
    public static int revision() { return revision; }

    public static void poll(Minecraft minecraft, boolean normal) {
        if (normal && SMOKE) smoke(minecraft);
        if (frames == null || minecraft.windowSurface().isAcquired()) return;
        frames.cancel();
        begin(minecraft, true);
    }

    public static void begin(Minecraft minecraft, boolean input) {
        if (frames == null || !frames.active()) return;
        var tracker = minecraft.getFramerateLimitTracker();
        FramerateThrottleReason reason = tracker.getThrottleReason();
        ReflexMode mode = CONFIG.mode;
        if (tracker.isHeavilyThrottled()) mode = ReflexMode.OFF;
        else if (reason != FramerateThrottleReason.NONE && mode == ReflexMode.ON_BOOST) mode = ReflexMode.ON;
        frames.begin(mode, tracker.getFramerateLimit(), input);
    }

    public static void click() {
        if (frames != null) frames.click();
        if (CONFIG.flash) flashUntil = System.nanoTime() + 80_000_000L;
    }

    public static boolean flashing() { return System.nanoTime() < flashUntil; }

    private static void smoke(Minecraft mc) {
        long now = System.nanoTime();
        if (started == 0) started = now;
        if (now - started > 90_000_000_000L) {
            LOGGER.warn("Reflex smoke timeout");
            mc.stop();
            return;
        }
        if (mc.level == null || !mc.isGameLoadFinished() || mc.gui.overlay() != null) return;
        if (loaded == 0) loaded = now;
        if (now - loaded < 5_000_000_000L * (step + 1)) return;
        if (frames != null && frames.applied() != null) {
            var snapshot = frames.samples().snapshot(now - 4_000_000_000L, frames.generation(), frames.applied().ordinal(), frames.interval());
            LOGGER.info("Smoke {}: {} frames, {} timeouts; input {}, frame {}, queue {}, GPU {}", frames.applied(), snapshot.frames(),
                    frames.timeouts(), snapshot.get(Metric.INPUT_TO_GPU), snapshot.get(Metric.FRAME_TO_GPU), snapshot.get(Metric.QUEUE), snapshot.get(Metric.GPU));
        }
        switch (step++) {
            case 0 -> CONFIG.mode = ReflexMode.ON;
            case 1 -> CONFIG.mode = ReflexMode.ON_BOOST;
            case 2 -> mc.getWindow().setWindowed(1080, 640);
            case 3 -> CONFIG.mode = ReflexMode.OFF;
            default -> mc.stop();
        }
    }
}
