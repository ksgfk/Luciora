package dev.luciora.diagnostics;

import dev.luciora.diagnostics.LatencySample.Metric;
import java.io.IOException;
import java.lang.foreign.MemorySegment;
import java.nio.file.Files;
import java.nio.file.Path;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

class LatencyTest {
    private final LatencyCollector collector = new LatencyCollector();

    @Test
    void delayedIncompleteReportsStayWithOriginalFrame() {
        collector.present(1, 1, 1, 0, 0, -1, false, true);
        collector.present(2, 1, 2, 1, 0, 6, true, false);
        long[] raw = {1, 105, 100, 115, 118, 120, 122, 160, 119, 127, 127, 134, 134, 0};
        var reports = MemorySegment.ofArray(raw);
        collector.read(2, reports, 1);
        assertEquals(-1, collector.get(1).micros(Metric.QUEUE));
        collector.read(1, reports, 1);
        assertEquals(7, collector.get(1).micros(Metric.QUEUE));
        assertEquals(-1, collector.get(1).micros(Metric.INPUT_TO_GPU));
        raw[13] = 150;
        collector.read(1, reports, 1);
        collector.read(1, reports, 1);
        var stats = collector.snapshot(0, 1, 0, 0);
        assertEquals(1, stats.frames());
        assertEquals(1, stats.get(Metric.INPUT_TO_GPU).count());
        assertEquals(0.045, stats.get(Metric.INPUT_TO_GPU).p50());
        assertEquals(0.05, stats.get(Metric.FRAME_TO_GPU).p50());
        raw[0] = 2;
        collector.read(1, reports, 1);
        assertEquals(-1, collector.get(2).micros(Metric.INPUT_TO_GPU));
        collector.present(4097, 2, 3, 2, 0, 0, true, true);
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

    @Test
    void benchmarkAlternatesAndExcludesTransitions(@TempDir Path folder) throws IOException {
        var run = new LatencyBenchmark(0, 1, 0, 260, false, 1920, 1080);
        assertFalse(run.matches(1, 144, false, 1920, 1080));
        int[] order = {0, 1, 2, 2, 1, 0, 0, 1, 2};
        long id = 0;
        for (int block = 0; block < 9; block++) {
            int mode = order[block];
            long t = (10 + block * 34L) * 1_000_000_000L;
            assertEquals(mode, run.mode(t));
            collector.present(++id, 1, t, mode, 0, -1, false, true);
            collector.present(++id, 1, t + 5_000_000_000L, mode, 0, 1, mode != 0, true);
            collector.get(id).us[Metric.INPUT_TO_GPU.ordinal()] = 3000 - mode * 1000;
            assertFalse(run.capture(t, collector));
        }
        assertTrue(run.capture(318_000_000_000L, collector));
        var result = run.export(folder, "D3D12");
        assertEquals(3, result.offMs());
        assertEquals(2, result.onMs());
        assertEquals(1, result.boostMs());
        assertEquals(10, Files.readAllLines(folder.resolve("frames.csv")).size());
        String json = Files.readString(folder.resolve("summary.json"));
        assertTrue(json.contains("\"backend\": \"D3D12\""));
        assertTrue(json.contains("\"p50SavedPercent\": 66.6667"));
        assertFalse(json.contains("NaN"));
        assertFalse(json.contains("revision"));
    }

    @Test
    void benchmarkExcludesMenuAndResumeFramesAndFreezesProgress(@TempDir Path folder) throws IOException {
        long second = 1_000_000_000L;
        var run = new LatencyBenchmark(0, 1, 0, 260, false, 1920, 1080);
        collector.present(1, 1, 15 * second, 0, 0, -1, false, true);
        collector.present(2, 1, 16 * second, 0, 0, -1, false, true);
        run.pause(16 * second, collector);
        var progress = run.progress(16 * second);
        assertEquals(LatencyBenchmark.Stage.SAMPLING, progress.stage());
        assertEquals(28, progress.seconds());
        collector.present(3, 1, 80 * second, 0, 0, -1, false, true);
        run.pause(80 * second, collector);
        assertFalse(run.capture(400 * second, collector));
        assertEquals(progress, run.progress(400 * second));
        assertEquals(0, run.mode(400 * second));
        run.resume(400 * second, collector);
        assertEquals(LatencyBenchmark.Stage.SETTLING, run.progress(401 * second).stage());
        collector.present(4, 1, 401 * second, 0, 0, -1, false, true);
        collector.present(5, 1, 405 * second, 0, 0, -1, false, true);
        assertFalse(run.capture(705 * second, collector));
        assertTrue(run.capture(706 * second, collector));
        run.export(folder, "VULKAN");
        var rows = Files.readAllLines(folder.resolve("frames.csv"));
        assertEquals(3, rows.size());
        assertTrue(rows.get(1).startsWith("1,1,OFF,1,1,"));
        assertTrue(rows.get(2).startsWith("1,1,OFF,1,5,"));
    }

    @Test
    void exportAcrossRingAndChunkBoundariesKeepsMissingReports(@TempDir Path folder) throws IOException {
        long now = 15_000_000_000L;
        collector.present(1, 1, now, 0, 0, -1, false, true);
        var run = new LatencyBenchmark(0, 1, 1, 260, false, 1920, 1080);
        for (int i = 1; i <= 10_000; i++) {
            now += i <= 100 ? 2_000_000 : 1_000_000;
            collector.present(i + 1, 1, now, 0, 0, -1, false, true);
            if (i % 100 != 0) collector.get(i + 1).us[Metric.INPUT_TO_GPU.ordinal()] = 1600;
            assertFalse(run.capture(now, collector));
        }
        assertTrue(run.capture(318_000_000_000L, collector));
        var result = run.export(folder, "VULKAN");
        assertEquals(1.6, result.offMs());
        assertTrue(result.summary().contains("ON N/A, BOOST N/A"));
        var rows = Files.readAllLines(folder.resolve("frames.csv"));
        assertEquals(10_001, rows.size());
        assertTrue(rows.getLast().startsWith("1,1,OFF,1,10001,0,0,,"));
        String json = Files.readString(folder.resolve("summary.json"));
        assertTrue(json.contains("\"backend\": \"VULKAN\""));
        assertTrue(json.contains("\"inputCoveragePercent\": 99.0000"));
        assertTrue(json.contains("\"onePercentLowFps\": 500.0000"));
        assertTrue(json.contains("\"p50SavedMs\": null"));
        assertFalse(json.contains("NaN"));
        assertFalse(json.contains("Infinity"));
    }
}
