package dev.luciora.latency;

import dev.luciora.bridge.LatencyDriver;
import dev.luciora.config.LucioraConfig;
import dev.luciora.config.ReflexMode;
import java.util.Objects;
import java.util.function.BooleanSupplier;

public final class LatencyController {
    private static final System.Logger LOGGER = System.getLogger("Luciora");

    public enum Status {
        NOT_READY, RUNTIME_UNAVAILABLE, UNSUPPORTED, NO_SWAPCHAIN, DEVICE_LOST, DRIVER_ERROR, READY
    }

    public interface PollHook {
        PollHook NOOP = new PollHook() {};

        default void beforePoll() {}

        default void afterBegin() {}

        default void afterPoll() {}
    }

    private final LucioraConfig.Reflex config;
    private LatencyFramePacer frames;
    private PollHook pollHook = PollHook.NOOP;
    private long flashUntil;
    private Status deviceStatus = Status.NOT_READY;
    private int runtimeError;

    public LatencyController(LucioraConfig config) {
        this.config = config.reflex();
    }

    public void setPollHook(PollHook hook) {
        this.pollHook = hook != null ? hook : PollHook.NOOP;
    }

    public void onRuntimeUnavailable(int error) {
        frames = null;
        deviceStatus = Status.RUNTIME_UNAVAILABLE;
        runtimeError = error;
    }

    public void onDeviceUnsupported(LatencyDriver driver) {
        Objects.requireNonNull(driver, "driver");
        runtimeError = LatencyDriver.OK;
        deviceStatus = Status.UNSUPPORTED;
        frames = new LatencyFramePacer(driver, false);
    }

    public void onDeviceReady(LatencyDriver driver) {
        Objects.requireNonNull(driver, "driver");
        runtimeError = LatencyDriver.OK;
        deviceStatus = Status.READY;
        frames = new LatencyFramePacer(driver);
    }

    public void onDeviceClosing() {
        try {
            if (frames != null) detach(frames.surface());
        } finally {
            frames = null;
            deviceStatus = Status.NOT_READY;
            runtimeError = LatencyDriver.OK;
        }
    }

    public boolean canAttach() {
        return frames != null && !frames.lost() && !frames.attached();
    }

    public void attach(long handle) {
        if (frames == null) throw new IllegalStateException("Reflex device is not ready");
        frames.attach(handle);
        if (isSupported()) {
            LOGGER.log(System.Logger.Level.INFO, "Reflex surface generation {0} ready; requested mode {1}", frames.generation(), config.mode());
        } else {
            LOGGER.log(System.Logger.Level.INFO, "PCL frame tracking surface generation {0} ready (Reflex unsupported)", frames.generation());
        }
    }

    public void detach(long handle) {
        if (frames == null || handle == 0 || handle != frames.surface()) return;
        frames.detach(handle);
    }

    public LucioraConfig.Reflex config() { return config; }
    public LatencyFramePacer frames() { return frames; }

    public Status status() {
        if (frames == null) return deviceStatus;
        if (frames.lost()) return Status.DEVICE_LOST;
        if (deviceStatus == Status.UNSUPPORTED) return Status.UNSUPPORTED;
        if (!frames.attached()) return Status.NO_SWAPCHAIN;
        if (!frames.active()) return Status.DRIVER_ERROR;
        if (frames.fallback()) return Status.NO_SWAPCHAIN;
        return Status.READY;
    }

    public int failureStatus() {
        return frames == null ? runtimeError : frames.failureStatus();
    }

    public boolean isSupported() {
        return switch (status()) {
            case READY, NO_SWAPCHAIN -> true;
            default -> false;
        };
    }

    public boolean canChangeMode() {
        return isSupported();
    }

    public ReflexMode displayedMode() {
        if (!isSupported()) return ReflexMode.OFF;
        return config.mode();
    }

    public void poll(boolean normal, BooleanSupplier begin) {
        PollHook hook = normal ? pollHook : PollHook.NOOP;
        hook.beforePoll();
        try {
            if (frames != null && begin.getAsBoolean()) hook.afterBegin();
        } finally {
            hook.afterPoll();
        }
    }

    public void begin(boolean throttled, boolean heavilyThrottled, boolean focused, int fps, boolean vsync, boolean input) {
        if (frames == null || !frames.active()) return;
        ReflexMode mode = config.mode();
        if (heavilyThrottled) mode = ReflexMode.OFF;
        else if ((!focused || throttled) && mode == ReflexMode.ON_BOOST) mode = ReflexMode.ON;
        frames.begin(mode, fps, vsync, input);
    }

    public void click() {
        if (frames != null) frames.click();
        if (config.flash()) flashUntil = System.nanoTime() + 80_000_000L;
    }

    public boolean flashing() {
        return System.nanoTime() < flashUntil;
    }
}
