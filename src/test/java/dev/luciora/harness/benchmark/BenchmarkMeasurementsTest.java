package dev.luciora.harness.benchmark;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import dev.luciora.bridge.NativeRenderer;
import java.lang.foreign.Arena;
import java.lang.foreign.ValueLayout;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
class BenchmarkMeasurementsTest {
    @Test
    void reportsAcrossChunkBoundaries(@TempDir Path directory) throws Exception {
        var m = new BenchmarkMeasurements(4097);
        var timings = new long[17];
        for (int i = 0; i < 4097; ++i) {
            m.frame(i, i, 0, 0, timings, 0);
            m.gpu(i);
        }
        assertThrows(IllegalStateException.class, () -> m.gpu(0));
        assertThrows(IllegalStateException.class, () -> m.frame(0, 0, 0, 0, timings, 0));
        var stats = m.finish(directory);
        assertEquals(4097, stats.getAsJsonObject("gpuFrameNs").get("samples").getAsInt());
        assertTrue(Files.readAllLines(directory.resolve("frames.csv")).getLast().startsWith("4096,4096,"));
    }

    @Test
    void externalWaitHasItsOwnNanosecondColumn(@TempDir Path directory) throws Exception {
        var measurements = new BenchmarkMeasurements(1);
        long[] nativeTimes = new long[17];
        nativeTimes[1] = 400_000;
        nativeTimes[16] = 2_000_000;
        measurements.frame(0, 1, 3_000_000, 0, nativeTimes, 0);
        var stats = measurements.finish(directory);
        assertEquals(2.0, stats.getAsJsonObject("nativeSyncWaitNs").get("p50Ms").getAsDouble());
        assertEquals(0.4, stats.getAsJsonObject("nativeCallNs").get("p50Ms").getAsDouble());
        var lines = Files.readAllLines(directory.resolve("frames.csv"));
        int column = Arrays.asList(lines.getFirst().split(",")).indexOf("nativeSyncWaitNs");
        assertEquals("2000000", lines.get(1).split(",")[column]);
    }
    @Test
    void lateBatchesFillTheOwningFrameAndExcludePartiallyMeasuredGpuTime(@TempDir Path directory) throws Exception {
        var measurements = new BenchmarkMeasurements(3);
        long[] times = new long[17];
        Arrays.fill(times, -1);
        try (var arena = Arena.ofConfined()) {
            int stride = NativeRenderer.TELEMETRY_BYTES;
            var records = arena.allocate(3L * stride, 8);
            for (int i = 0; i < 3; ++i) {
                var entry = records.asSlice((long)stride * i, stride);
                entry.set(ValueLayout.JAVA_LONG, 136, i % 2);
                entry.set(ValueLayout.JAVA_LONG, 152, i);
                entry.set(ValueLayout.JAVA_LONG, 0, i + 1L);
                entry.set(ValueLayout.JAVA_INT, 8, i == 1 ? 0 : 1);
                entry.set(ValueLayout.JAVA_LONG, 16, i == 1 ? 0 : 3_000_000L + i);
                entry.set(ValueLayout.JAVA_LONG, 24, (i + 1) * 100L);
                entry.set(ValueLayout.JAVA_LONG, 80, 11 + i);  // terrain_records
                entry.set(ValueLayout.JAVA_LONG, 104, 21 + i); // bind_calls
                entry.set(ValueLayout.JAVA_LONG, 112, 31 + i); // vertex_capacity
            }
            records.set(ValueLayout.JAVA_LONG, stride + 216L, 9000);
            records.set(ValueLayout.JAVA_INT, stride + 8L, 2);
            records.set(ValueLayout.JAVA_LONG, stride + 224L, 0);
            records.set(ValueLayout.JAVA_LONG, stride + 232L, 20_000);
            measurements.expect(1);
            measurements.expect(2);
            measurements.frame(0, 1, 2, 3, times, 1000);
            measurements.expect(3);
            measurements.receive(records.asSlice(0, stride));
            measurements.receive(records.asSlice(stride, stride));
            measurements.receive(records.asSlice(2L * stride, stride));
            measurements.frame(1, 1, 2, 3, times, 0);
        }
        var stats = measurements.finish(directory);
        assertEquals(1, stats.getAsJsonObject("gpuFrameNs").get("samples").getAsInt());
        assertEquals(3.000002, stats.getAsJsonObject("gpuFrameNs").get("p50Ms").getAsDouble());
        var lines = Files.readAllLines(directory.resolve("frames.csv"));
        assertEquals("300", lines.get(1).split(",")[6]);
        assertEquals("300", lines.get(2).split(",")[6]);
        var header = Arrays.asList(lines.getFirst().split(","));
        var firstFrame = lines.get(1).split(",");
        assertEquals("8000", firstFrame[header.indexOf("inputToPresentNs")]);
        assertEquals("0", firstFrame[header.indexOf("driverRenderQueueNs")]);
        assertEquals(1, stats.getAsJsonObject("driverRenderQueueNs").get("samples").getAsInt());
        assertEquals(0.02, stats.getAsJsonObject("driverPcLatencyNs").get("p50Ms").getAsDouble());
        assertEquals("-1", lines.get(2).split(",")[header.indexOf("inputToPresentNs")]);
        assertEquals("23", firstFrame[header.indexOf("terrainDrawRecords")]);
        assertEquals("43", firstFrame[header.indexOf("geometryAndPostBindCalls")]);
        assertEquals("32", firstFrame[header.indexOf("terrainVertexCapacityBytes")]);
        var slotRecords = Files.readAllLines(directory.resolve("frame-slot-memory.csv"));
        assertTrue(slotRecords.get(2).startsWith("0,2,1,0,1,"));
        assertTrue(slotRecords.get(3).startsWith("1,3,0,0,2,"));
        assertEquals(3, stats.getAsJsonObject("linearOverflowCallsPerBatch").get("sum").getAsLong());
    }

    @Test
    void passTimingsMergeBatchesAndOmitIncompleteFrames(@TempDir Path directory) throws Exception {
        var measurements = new BenchmarkMeasurements(4);
        for (int i = 0; i < 4; ++i) {
            measurements.expect(2L * i);
            measurements.expect(2L * i + 1);
            measurements.frame(i, 0, 0, 0, new long[17], 0);
        }
        try (var arena = Arena.ofConfined()) {
            var record = arena.allocate(NativeRenderer.TELEMETRY_BYTES, 8);
            record.set(ValueLayout.JAVA_INT, 12, 1);
            int start = NativeRenderer.TELEMETRY_HEADER_BYTES;
            record.setString(start + 8, "Urp.Fog");
            for (int i = 6; i >= 0; --i) {
                record.set(ValueLayout.JAVA_LONG, 0, i);
                record.set(ValueLayout.JAVA_INT, 8, i == 2 ? 0 : 1);
                record.set(ValueLayout.JAVA_LONG, start, i < 4 ? (i + 1L) * 100_000 : 0);
                measurements.receive(record);
            }
            record.set(ValueLayout.JAVA_INT, 8, 5);
            assertThrows(IllegalStateException.class, () -> measurements.batch(0, record));
        }
        var pass = measurements.finish(directory).getAsJsonObject("gpuPassNs").getAsJsonObject("Urp.Fog");
        assertEquals(2, pass.get("samples").getAsInt());
        assertEquals(0, pass.get("p50Ms").getAsDouble());
        assertEquals(.3, pass.get("maxMs").getAsDouble());
        assertEquals(Arrays.asList("frame,\"Urp.Fog\"", "0,300000", "1,-1", "2,0", "3,-1"),
                     Files.readAllLines(directory.resolve("gpu-passes.csv")));
    }
    @Test
    void byteAndCallCountsRemainUnscaledAndExcludeUnavailableReferenceValues() {
        var stats = BenchmarkMeasurements.distribution(new long[] {-1, 256, 512, 1024}, 4, false);
        assertEquals(512, stats.get("p50").getAsLong());
        assertEquals(1792, stats.get("sum").getAsLong());
        assertFalse(stats.has("p50Ms"));
    }
    @Test
    void quantilesUseOnlyAvailableSamplesAndRetainTailSpikes() {
        var stats = BenchmarkMeasurements.distribution(new long[] {-1, 1_000_000, 2_000_000, 3_000_000, 100_000_000}, 5);
        assertEquals(4, stats.get("samples").getAsInt());
        assertEquals(2, stats.get("p50Ms").getAsDouble());
        assertEquals(100, stats.get("p99Ms").getAsDouble());
        assertFalse(BenchmarkMeasurements.distribution(new long[] {-1}, 1).has("p50Ms"));
    }
}
