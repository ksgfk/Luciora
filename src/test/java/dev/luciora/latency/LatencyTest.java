package dev.luciora.latency;

import dev.luciora.bridge.LatencyDriver.Timing;
import dev.luciora.latency.LatencySample.Metric;
import org.junit.jupiter.api.Test;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

class LatencyTest {
    private final LatencyCollector collector = new LatencyCollector();

    @Test
    void delayedIncompleteReportsStayWithOriginalFrame() {
        collector.present(1, 1, 1, 0, 0, -1, true);
        collector.present(2, 1, 2, 1, 0, 6, false);
        var reports = new Timing(1, 105, 100, 115, 118, 120, 122, 160, 119, 127, 127, 134, 134, 0);
        collector.accept(2, reports);
        assertEquals(-1, collector.get(1).micros(Metric.QUEUE));
        collector.accept(1, reports);
        assertEquals(7, collector.get(1).micros(Metric.QUEUE));
        assertEquals(-1, collector.get(1).micros(Metric.INPUT_TO_GPU));
        reports = new Timing(1, 105, 100, 115, 118, 120, 122, 160, 119, 127, 127, 134, 134, 150);
        collector.accept(1, reports);
        collector.accept(1, reports);
        var stats = collector.snapshot(0, 1, 0, 0);
        assertEquals(1, stats.frames());
        assertEquals(1, stats.get(Metric.INPUT_TO_GPU).count());
        assertEquals(0.045, stats.get(Metric.INPUT_TO_GPU).p50());
        assertEquals(0.05, stats.get(Metric.FRAME_TO_GPU).p50());
        reports = new Timing(2, 105, 100, 115, 118, 120, 122, 160, 119, 127, 127, 134, 134, 150);
        collector.accept(1, reports);
        assertEquals(-1, collector.get(2).micros(Metric.INPUT_TO_GPU));
        collector.present(4097, 2, 3, 2, 0, 0, true);
        assertNull(collector.get(1));
        assertEquals(-1, collector.get(4097).micros(Metric.INPUT_TO_GPU));
    }

    @Test
    void percentilesAreNearestRank() {
        long[] values = new long[100];
        for (int i = 0; i < 100; i++) values[i] = (100 - i) * 1000L;
        var stats = LatencyStatistics.summarize(values, 100);
        assertEquals(50.5, stats.mean());
        assertEquals(50, stats.p50());
        assertEquals(95, stats.p95());
        assertEquals(99, stats.p99());
        assertTrue(Double.isNaN(LatencyStatistics.summarize(values, 0).mean()));
    }
}
