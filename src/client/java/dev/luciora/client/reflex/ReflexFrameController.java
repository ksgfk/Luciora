package dev.luciora.client.reflex;

import dev.luciora.bridge.LatencyDriver;
import dev.luciora.bridge.LatencyDriver.Marker;
import dev.luciora.diagnostics.LatencyCollector;

/** Render-thread state. A sleep belongs to a present interval, a marker to a frame and a chain generation. */
public final class ReflexFrameController {
    private enum State { IDLE, SIMULATING, RENDERING, SUBMITTED, PRESENTING }

    private final LatencyDriver driver;
    private final LatencyCollector samples = new LatencyCollector();
    private State state = State.IDLE;
    private ReflexMode applied;
    private int interval;
    private long chain;
    private long generation;
    private long frame;
    private long frameGeneration;
    private boolean issued;
    private boolean paced;
    private boolean input;
    private boolean presented;
    private boolean lost;
    private boolean failed;
    private int failureStatus;
    private boolean lastPaced;
    private long sleepUs;
    private int presents;
    private int timeouts;

    public ReflexFrameController(LatencyDriver driver) {
        this.driver = driver;
    }

    public void attach(long handle) {
        if (chain != 0 || handle == 0) throw new IllegalStateException("Invalid swapchain transition");
        chain = handle;
        generation++;
        issued = false;
        failed = false;
        failureStatus = LatencyDriver.OK;
        lastPaced = false;
        applied = null;
        cancel();
    }

    public void detach(long handle) {
        if (chain == 0 || chain != handle) return;
        cancel();
        if (!lost && issuedOrEnabled()) {
            int result = driver.mode(chain, false, false, 0);
            if (!success(result) && !lost) throw new IllegalStateException("Cannot drain latency semaphore: " + result);
        }
        chain = 0;
        applied = null;
    }

    private boolean issuedOrEnabled() {
        return issued || applied != null && applied != ReflexMode.OFF;
    }

    public static int intervalUs(int fps) {
        return fps <= 0 || fps >= 260 ? 0 : Math.ceilDiv(1_000_000, fps);
    }

    public void begin(ReflexMode mode, int fps, boolean sampleInput) {
        if (!active() || state != State.IDLE) return;
        int target = mode == ReflexMode.OFF ? 0 : intervalUs(fps);
        if (mode != applied || interval != target) {
            int result = driver.mode(chain, mode != ReflexMode.OFF, mode == ReflexMode.ON_BOOST, target);
            if (!success(result)) return;
            applied = mode;
            interval = target;
        }
        frame++;
        frameGeneration = generation;
        input = sampleInput;
        paced = false;
        presented = false;
        sleepUs = -1;
        if (mode != ReflexMode.OFF && !issued) {
            issued = true;
            long start = System.nanoTime();
            int result = driver.sleep(chain, Math.max(50_000_000L, target * 1000L + 20_000_000L));
            sleepUs = (System.nanoTime() - start) / 1000;
            if (result == LatencyDriver.TIMEOUT) timeouts++;
            else if (!success(result)) return;
            else paced = true;
        }
        state = State.SIMULATING;
        if (mark(Marker.SIMULATION_START) && input) mark(Marker.INPUT_SAMPLE);
    }

    public void click() {
        if (state == State.SIMULATING && input) mark(Marker.TRIGGER_FLASH);
    }

    public void render(boolean acquired) {
        if (!acquired) {
            cancel();
            return;
        }
        if (state == State.SIMULATING && mark(Marker.SIMULATION_END) && mark(Marker.RENDER_START)) state = State.RENDERING;
    }

    public void submitted() {
        if (state == State.RENDERING && mark(Marker.RENDER_END)) state = State.SUBMITTED;
    }

    public void beforePresent(long handle) {
        if (handle == chain && state == State.SUBMITTED && mark(Marker.PRESENT_START)) state = State.PRESENTING;
    }

    public void afterPresent(long handle, boolean accepted) {
        if (handle != chain) return;
        issued = false;
        if (state != State.PRESENTING || !mark(Marker.PRESENT_END) || !accepted) {
            cancel();
            return;
        }
        state = State.IDLE;
        presented = true;
        lastPaced = paced;
        samples.present(frame, generation, System.nanoTime(), applied.ordinal(), interval, sleepUs, paced, input);
        if (++presents % 8 == 0) success(driver.collect(chain, generation, samples));
    }

    public boolean skipLimiter(int fps) {
        return active() && presented && paced && frameGeneration == generation && interval == intervalUs(fps) && interval > 0;
    }

    public void cancel() {
        state = State.IDLE;
        paced = false;
        presented = false;
    }

    private boolean mark(Marker marker) {
        return active() && generation == frameGeneration && success(driver.mark(chain, frame, marker));
    }

    private boolean success(int result) {
        if (result == LatencyDriver.OK) return true;
        lost = result == LatencyDriver.DEVICE_LOST;
        failed = true;
        failureStatus = result;
        cancel();
        return false;
    }

    public boolean active() { return chain != 0 && !failed && !lost; }
    public boolean attached() { return chain != 0; }
    public long chain() { return chain; }
    public boolean lost() { return lost; }
    public int failureStatus() { return failureStatus; }
    public boolean lastPaced() { return lastPaced; }
    public long generation() { return generation; }
    public int interval() { return interval; }
    public ReflexMode applied() { return applied; }
    public int timeouts() { return timeouts; }
    public LatencyCollector samples() { return samples; }
}
