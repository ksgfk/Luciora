package dev.luciora.client.reflex;

import dev.luciora.bridge.LatencyDriver;
import dev.luciora.bridge.LatencyDriver.Marker;
import dev.luciora.bridge.LatencyDriver.Pacing;
import dev.luciora.diagnostics.LatencyCollector;

/** One simulation token per native frame. Submission and presentation markers belong to the presenter. */
public final class ReflexFrameController {
    private enum State { IDLE, SIMULATING, PRESENTING }

    private final LatencyDriver driver;
    private final Runnable onFallback;
    private final boolean reflexSupported;
    private final LatencyCollector samples = new LatencyCollector();
    private State state = State.IDLE;
    private ReflexMode applied;
    private Pacing pacing;
    private int interval;
    private long surface;
    private long generation;
    private long frame;
    private boolean paced;
    private boolean input;
    private boolean fallback;
    private int failureStatus;
    private boolean lastPaced;
    private long sleepUs;
    private int presents;
    private int timeouts;

    public ReflexFrameController(LatencyDriver driver) {
        this(driver, () -> {}, true);
    }

    ReflexFrameController(LatencyDriver driver, Runnable onFallback) {
        this(driver, onFallback, true);
    }

    ReflexFrameController(LatencyDriver driver, Runnable onFallback, boolean reflexSupported) {
        this.driver = driver;
        this.onFallback = onFallback;
        this.reflexSupported = reflexSupported;
    }

    public void attach(long handle) {
        if (surface != 0 || handle == 0 || lost()) throw new IllegalStateException("Invalid surface transition");
        surface = handle;
        generation++;
        failureStatus = LatencyDriver.OK;
        presents = 0;
        cancel();
    }

    public void detach(long handle) {
        if (surface == 0 || surface != handle) return;
        cancel();
        surface = 0;
        applied = null;
        fallback = false;
    }

    public static int intervalUs(int fps) {
        return fps <= 0 || fps >= 260 ? 0 : Math.ceilDiv(1_000_000, fps);
    }

    public void begin(ReflexMode mode, int fps, boolean vsync, boolean sampleInput) {
        if (!active() || inFrame()) return;
        int nativeMode = reflexSupported ? mode.ordinal() + 1 : 0;
        int target = !reflexSupported || mode == ReflexMode.OFF ? 0 : intervalUs(fps);
        long timeoutMs = Math.max(50L, Math.ceilDiv(target, 1000) + 20L);
        var requested = new Pacing(nativeMode, target, vsync, timeoutMs);
        long start = System.nanoTime();
        // Native mode zero disables Reflex while pacing VSync admission and keeping PCL markers active.
        var result = driver.beginFrame(surface, requested);
        sleepUs = reflexSupported ? (System.nanoTime() - start) / 1000 : -1;
        if (result.status() == LatencyDriver.TIMEOUT) timeouts++;
        else if (!success(result.status())) return;
        if (result.frameId() == 0) {
            success(LatencyDriver.ERROR);
            return;
        }
        applied = reflexSupported ? mode : null;
        pacing = requested;
        interval = target;
        frame = result.frameId();
        input = sampleInput;
        paced = reflexSupported && result.paced();
        state = State.SIMULATING;
        if (mark(Marker.SIMULATION_START) && input) mark(Marker.INPUT_SAMPLE);
    }

    public void click() {
        if (state == State.SIMULATING && input) mark(Marker.TRIGGER_FLASH);
    }

    public long endSimulation() {
        if (state != State.SIMULATING || !mark(Marker.SIMULATION_END)) return 0;
        state = State.PRESENTING;
        return frame;
    }

    public void onPresent(long handle, boolean presented, boolean reflexFallback) {
        if (surface == 0 || surface != handle) return;
        if (!reflexSupported) {
            cancel();
            return;
        }
        if (!fallback && reflexFallback) onFallback.run();
        fallback = reflexFallback;
        if (state != State.PRESENTING || !presented) {
            cancel();
            return;
        }
        state = State.IDLE;
        pacing = null;
        // Admission in fallback can succeed without any driver FPS limit.
        lastPaced = paced && !fallback;
        samples.present(frame, generation, System.nanoTime(), applied.ordinal(), interval, sleepUs, lastPaced, input);
        if (++presents % 8 == 0) success(driver.collect(surface, generation, samples));
    }

    public boolean skipLimiter(int fps) {
        return reflexSupported && active() && !inFrame() && lastPaced && interval == intervalUs(fps) && interval > 0;
    }

    public void cancel() {
        state = State.IDLE;
        pacing = null;
        lastPaced = false;
    }

    private boolean mark(Marker marker) {
        return success(driver.mark(surface, frame, marker));
    }

    private boolean success(int result) {
        if (result == LatencyDriver.OK) return true;
        failureStatus = result;
        cancel();
        return false;
    }

    public boolean inFrame() { return state != State.IDLE; }
    public boolean fallback() { return fallback; }
    public boolean active() { return attached() && failureStatus == LatencyDriver.OK; }
    public boolean attached() { return surface != 0; }
    public long surface() { return surface; }
    public boolean lost() { return failureStatus == LatencyDriver.DEVICE_LOST; }
    public int failureStatus() { return failureStatus; }
    public boolean lastPaced() { return lastPaced; }
    public long generation() { return generation; }
    public int interval() { return interval; }
    public Pacing pacing() { return pacing; }
    public ReflexMode applied() { return applied; }
    public int timeouts() { return timeouts; }
    public LatencyCollector samples() { return samples; }
}
