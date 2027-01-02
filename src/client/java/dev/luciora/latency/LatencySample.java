package dev.luciora.latency;

import dev.luciora.bridge.LatencyDriver.Timing;
import java.util.Arrays;

/** One slot in the render-thread ring. Missing durations are -1, including absent input markers. */
public final class LatencySample {
    public enum Metric {
        INPUT_TO_GPU, FRAME_TO_GPU, QUEUE, GPU, SIMULATION, SUBMIT, DRIVER, PRESENT, SLEEP, FRAME_INTERVAL
    }

    static final Metric[] METRICS = Metric.values();
    final long[] us = new long[METRICS.length];
    long id;
    long generation;
    long timeNs;
    int mode;
    int intervalUs;
    boolean input;

    void reset(long frame, long chainGeneration, long now, int appliedMode, int interval, long sleepUs,
               boolean sampled, long frameIntervalUs) {
        id = frame;
        generation = chainGeneration;
        timeNs = now;
        mode = appliedMode;
        intervalUs = interval;
        input = sampled;
        Arrays.fill(us, -1);
        us[Metric.SLEEP.ordinal()] = sleepUs;
        us[Metric.FRAME_INTERVAL.ordinal()] = frameIntervalUs;
    }

    void read(Timing timing) {
        if (input) duration(Metric.INPUT_TO_GPU, timing.input(), timing.gpuEnd());
        duration(Metric.FRAME_TO_GPU, timing.simulationStart(), timing.gpuEnd());
        duration(Metric.QUEUE, timing.queueStart(), timing.queueEnd());
        duration(Metric.GPU, timing.gpuStart(), timing.gpuEnd());
        duration(Metric.SIMULATION, timing.simulationStart(), timing.simulationEnd());
        duration(Metric.SUBMIT, timing.submitStart(), timing.submitEnd());
        duration(Metric.DRIVER, timing.driverStart(), timing.driverEnd());
        duration(Metric.PRESENT, timing.presentStart(), timing.presentEnd());
    }

    private void duration(Metric metric, long start, long end) {
        if (start > 0 && end >= start) us[metric.ordinal()] = end - start;
    }

    public long micros(Metric metric) {
        return us[metric.ordinal()];
    }
}
