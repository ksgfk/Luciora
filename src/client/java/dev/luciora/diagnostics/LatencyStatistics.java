package dev.luciora.diagnostics;

import java.util.Arrays;

/** Nearest-rank percentiles. Each metric has its own sample count. */
public record LatencyStatistics(int count, double mean, double p50, double p95, double p99) {
    static LatencyStatistics summarize(long[] values, int count) {
        if (count == 0) return new LatencyStatistics(0, Double.NaN, Double.NaN, Double.NaN, Double.NaN);
        Arrays.sort(values, 0, count);
        double total = 0;
        for (int i = 0; i < count; i++) total += values[i];
        return new LatencyStatistics(count, total / count / 1000, percentile(values, count, 50),
                percentile(values, count, 95), percentile(values, count, 99));
    }

    private static double percentile(long[] values, int count, int rank) {
        return values[Math.ceilDiv(count * rank, 100) - 1] / 1000.0;
    }
}
