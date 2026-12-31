package dev.luciora.client.reflex;

import com.mojang.blaze3d.platform.FramerateLimitTracker.FramerateThrottleReason;
import dev.luciora.bridge.LatencyDriver;
import dev.luciora.client.benchmark.ReflexBenchmarkController;
import dev.luciora.client.config.ReflexConfig;
import java.util.Objects;
import net.minecraft.client.Minecraft;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

public final class ReflexController {
    private static final Logger LOGGER = LoggerFactory.getLogger("Luciora");

    public enum Status {
        NOT_READY, RUNTIME_UNAVAILABLE, UNSUPPORTED, NO_SWAPCHAIN, DEVICE_LOST, DRIVER_ERROR, READY, BENCHMARK
    }

    public interface PollHook {
        PollHook NOOP = new PollHook() {};

        default void beforePoll(Minecraft minecraft) {}

        default void afterBegin(Minecraft minecraft) {}

        default void afterPoll(Minecraft minecraft) {}
    }

    @FunctionalInterface
    interface FrameSource {
        boolean tryBegin(ReflexController controller, Minecraft minecraft);
    }

    private final ReflexConfig config;
    private final ReflexBenchmarkController benchmarks = new ReflexBenchmarkController();
    private ReflexFrameController frames;
    private PollHook pollHook = PollHook.NOOP;
    private long flashUntil;
    private int revision;
    private Status deviceStatus = Status.NOT_READY;
    private int runtimeError;

    public ReflexController(ReflexConfig config) {
        this.config = Objects.requireNonNull(config, "config");
    }

    public void setPollHook(PollHook hook) {
        this.pollHook = hook != null ? hook : PollHook.NOOP;
    }

    public void onRuntimeUnavailable(int error) {
        frames = null;
        revision = 0;
        deviceStatus = Status.RUNTIME_UNAVAILABLE;
        runtimeError = error;
    }

    public void onDeviceUnsupported(int revision) {
        frames = null;
        this.revision = revision;
        deviceStatus = Status.UNSUPPORTED;
        runtimeError = LatencyDriver.OK;
    }

    public void onDeviceReady(LatencyDriver driver, int revision) {
        Objects.requireNonNull(driver, "driver");
        if (revision < VulkanReflex.MIN_REVISION) {
            onDeviceUnsupported(revision);
            return;
        }
        this.revision = revision;
        runtimeError = LatencyDriver.OK;
        deviceStatus = Status.READY;
        frames = new ReflexFrameController(driver);
    }

    public void onDeviceClosing() {
        try {
            if (frames != null) detach(frames.chain());
        } finally {
            frames = null;
            revision = 0;
            deviceStatus = Status.NOT_READY;
            runtimeError = LatencyDriver.OK;
        }
    }

    public void awaitPendingWork() {
        benchmarks.awaitExport();
    }

    public boolean canAttach() {
        return frames != null && !frames.lost() && !frames.attached();
    }

    public void attach(long handle) {
        if (frames == null) throw new IllegalStateException("Reflex device is not ready");
        frames.attach(handle);
        LOGGER.info("Reflex swapchain generation {} ready; requested mode {}", frames.generation(), config.mode());
    }

    public void detach(long handle) {
        if (frames == null || handle == 0 || handle != frames.chain()) return;
        benchmarks.onSwapchainChanged();
        frames.detach(handle);
    }

    public ReflexConfig config() { return config; }
    public ReflexFrameController frames() { return frames; }
    public int revision() { return revision; }
    public ReflexBenchmarkController benchmarks() { return benchmarks; }

    public Status status() {
        if (frames == null) return deviceStatus;
        if (frames.lost()) return Status.DEVICE_LOST;
        if (!frames.attached()) return Status.NO_SWAPCHAIN;
        if (!frames.active()) return Status.DRIVER_ERROR;
        return benchmarks.active() ? Status.BENCHMARK : Status.READY;
    }

    public int failureStatus() {
        return frames == null ? runtimeError : frames.failureStatus();
    }

    public boolean isSupported() {
        return switch (status()) {
            case READY, NO_SWAPCHAIN, BENCHMARK -> true;
            default -> false;
        };
    }

    public boolean canChangeMode() {
        return isSupported() && !benchmarks.active();
    }

    public ReflexMode displayedMode() {
        if (!isSupported()) return ReflexMode.OFF;
        return benchmarks.active() ? benchmarks.mode(System.nanoTime()) : config.mode();
    }

    public boolean canStartBenchmark(boolean inWorld) {
        return inWorld && status() == Status.READY && !benchmarks.busy();
    }

    public boolean startBenchmark(Minecraft mc) {
        if (!canStartBenchmark(mc.level != null)) return false;
        benchmarks.start(frames, mc.options.framerateLimit().get(), mc.options.enableVsync().get(),
                mc.getWindow().getWidth(), mc.getWindow().getHeight(), revision);
        return true;
    }

    public void poll(Minecraft minecraft, boolean normal) {
        poll(minecraft, normal, ReflexController::beginFromMinecraft);
    }

    void poll(Minecraft minecraft, boolean normal, FrameSource source) {
        PollHook hook = normal ? pollHook : PollHook.NOOP;
        hook.beforePoll(minecraft);
        try {
            if (normal) benchmarks.update(minecraft, frames);
            if (frames == null || !source.tryBegin(this, minecraft)) return;
            hook.afterBegin(minecraft);
        } finally {
            hook.afterPoll(minecraft);
        }
    }

    private static boolean beginFromMinecraft(ReflexController controller, Minecraft minecraft) {
        if (minecraft.windowSurface().isAcquired()) return false;
        controller.frames.cancel();
        controller.begin(minecraft, true);
        return true;
    }

    public void begin(Minecraft minecraft, boolean input) {
        if (frames == null || !frames.active()) return;
        var tracker = minecraft.getFramerateLimitTracker();
        ReflexMode benchmarkMode = benchmarks.active() ? benchmarks.mode(System.nanoTime()) : null;
        begin(tracker.getThrottleReason(), tracker.isHeavilyThrottled(), minecraft.isWindowActive(),
                tracker.getFramerateLimit(), input, benchmarkMode);
    }

    void begin(FramerateThrottleReason reason, boolean heavilyThrottled, boolean focused, int fps, boolean input, ReflexMode benchmarkMode) {
        if (frames == null || !frames.active()) return;
        ReflexMode mode = config.mode();
        if (heavilyThrottled) mode = ReflexMode.OFF;
        else if (benchmarkMode != null) mode = benchmarkMode;
        else if ((!focused || reason != FramerateThrottleReason.NONE) && mode == ReflexMode.ON_BOOST) mode = ReflexMode.ON;
        frames.begin(mode, fps, input);
    }

    public void click() {
        if (frames != null) frames.click();
        if (config.flash()) flashUntil = System.nanoTime() + 80_000_000L;
    }

    public boolean flashing() {
        return System.nanoTime() < flashUntil;
    }
}
