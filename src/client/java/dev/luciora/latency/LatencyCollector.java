package dev.luciora.latency;

import dev.luciora.bridge.LatencyDriver.Timing;
import dev.luciora.bridge.LatencyDriver.TimingSink;
import java.util.Arrays;

public final class LatencyCollector implements TimingSink {
    private static final int SIZE = 4096;
    private final LatencySample[] ring = new LatencySample[SIZE];
    private final long[] scratch = new long[SIZE];
    private long newest;
    private long previousNs;

    public LatencyCollector() {
        Arrays.setAll(ring, i -> new LatencySample());
    }

    public void present(long frame, long generation, long now, int mode, int interval, long sleepUs, boolean input) {
        long elapsed = previousNs == 0 ? -1 : (now - previousNs) / 1000;
        previousNs = now;
        newest = frame;
        slot(frame).reset(frame, generation, now, mode, interval, sleepUs, input, elapsed);
    }

    private LatencySample slot(long frame) {
        return ring[(int) frame & (SIZE - 1)];
    }

    public LatencySample get(long id) {
        LatencySample sample = slot(id);
        return id > 0 && sample.id == id ? sample : null;
    }

    public long newest() {
        return newest;
    }

    @Override
    public void accept(long generation, Timing timing) {
        LatencySample sample = get(timing.frame());
        if (sample != null && sample.generation == generation) sample.read(timing);
    }

    public record Snapshot(int frames, LatencyStatistics[] metrics) {
        public LatencyStatistics get(LatencySample.Metric metric) {
            return metrics[metric.ordinal()];
        }
    }

    public Snapshot snapshot(long since, long generation, int mode, int interval) {
        LatencyStatistics[] results = new LatencyStatistics[LatencySample.METRICS.length];
        int frames = 0;
        for (int m = 0; m < results.length; m++) {
            int count = 0;
            for (LatencySample s : ring) {
                if (s.id == 0 || s.timeNs < since || generation != s.generation || mode != s.mode || interval != s.intervalUs) continue;
                if (m == 0) frames++;
                if (s.us[m] >= 0) scratch[count++] = s.us[m];
            }
            results[m] = LatencyStatistics.summarize(scratch, count);
        }
        return new Snapshot(frames, results);
    }
}
