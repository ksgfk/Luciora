package dev.luciora.diagnostics;

import java.lang.foreign.MemorySegment;
import java.util.Arrays;

import static java.lang.foreign.ValueLayout.JAVA_LONG;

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
    boolean paced;
    boolean input;

    void reset(long frame, long chainGeneration, long now, int appliedMode, int interval, long sleepUs,
               boolean driverPaced, boolean sampled, long frameIntervalUs) {
        id = frame;
        generation = chainGeneration;
        timeNs = now;
        mode = appliedMode;
        intervalUs = interval;
        paced = driverPaced;
        input = sampled;
        Arrays.fill(us, -1);
        us[Metric.SLEEP.ordinal()] = sleepUs;
        us[Metric.FRAME_INTERVAL.ordinal()] = frameIntervalUs;
    }

    void read(MemorySegment reports, long base) {
        if (input) duration(Metric.INPUT_TO_GPU, reports, base, 1, 13);
        duration(Metric.FRAME_TO_GPU, reports, base, 2, 13);
        duration(Metric.QUEUE, reports, base, 10, 11);
        duration(Metric.GPU, reports, base, 12, 13);
        duration(Metric.SIMULATION, reports, base, 2, 3);
        duration(Metric.SUBMIT, reports, base, 4, 5);
        duration(Metric.DRIVER, reports, base, 8, 9);
        duration(Metric.PRESENT, reports, base, 6, 7);
    }

    private void duration(Metric metric, MemorySegment data, long base, int first, int last) {
        long start = data.getAtIndex(JAVA_LONG, base + first);
        long end = data.getAtIndex(JAVA_LONG, base + last);
        if (start > 0 && end >= start) us[metric.ordinal()] = end - start;
    }

    public long micros(Metric metric) {
        return us[metric.ordinal()];
    }
}
