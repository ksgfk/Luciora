package dev.luciora.harness.benchmark;

import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotNull;

import dev.luciora.diagnostics.SceneTelemetry;

import java.lang.foreign.Arena;

import org.junit.jupiter.api.Test;

final class BenchmarkTelemetryTest {
    @Test
    void retiredMainViewCountsAndVanillaPassTimingsAccumulate() {
        var previous = SceneTelemetry.frameObserver();
        var previousCapture = Benchmark.terrainStageCapture;
        Benchmark.terrainStageCapture = null;
        try (var arena = Arena.ofConfined()) {
            var telemetry = new BenchmarkTelemetry(true);
            assertNotNull(Benchmark.terrainStageCapture);
            var record = arena.allocate(360, 8);
            record.set(JAVA_LONG, 80, 16);
            record.set(JAVA_LONG, 312, 174);
            record.set(JAVA_LONG, 320, 5);
            record.set(JAVA_LONG, 328, 1);
            record.set(JAVA_LONG, 256, 19);
            record.set(JAVA_LONG, 280, 6_000_000_000L);
            record.set(JAVA_LONG, 288, 72);
            record.set(JAVA_LONG, 296, 8);
            record.set(JAVA_LONG, 304, 3);
            telemetry.retired(record);
            telemetry.retired(record);
            assertEquals(12_000_000_000L, Benchmark.solidIndices);
            assertEquals(144, Benchmark.cutoutIndices);
            assertEquals(16, Benchmark.solidRecords);
            assertEquals(6, Benchmark.cutoutRecords);
            assertEquals(348, Benchmark.translucentIndices);
            assertEquals(10, Benchmark.translucentRecords);
            assertEquals(2, Benchmark.translucentMdi);
            assertEquals(Benchmark.terrainRecords, Benchmark.solidRecords + Benchmark.cutoutRecords + Benchmark.translucentRecords);
            assertEquals(38, Benchmark.depthRecords);

            telemetry.pass("World.Solid", 111);
            telemetry.pass("World.Cutout", 222);
            telemetry.pass("World.Translucent", 333);
            telemetry.pass("World.Canvas", 40);
            telemetry.pass("Titan.DeferredLighting", 300);
            telemetry.pass("Depth.VanillaPacked", 444);
            assertEquals(1006, Benchmark.worldGpuNs);
            assertEquals(111, Benchmark.solidGpuNs);
            assertEquals(222, Benchmark.cutoutGpuNs);
            assertEquals(333, Benchmark.translucentGpuNs);
            assertEquals(444, Benchmark.depthGpuNs);
        } finally {
            SceneTelemetry.observeFrames(previous);
            Benchmark.terrainStageCapture = previousCapture;
            Benchmark.terrainRecords = Benchmark.depthRecords = 0;
            Benchmark.translucentIndices = Benchmark.translucentRecords = Benchmark.translucentMdi = 0;
            Benchmark.solidIndices = Benchmark.cutoutIndices = Benchmark.solidRecords = Benchmark.cutoutRecords = 0;
            Benchmark.worldGpuNs = Benchmark.depthGpuNs = 0;
            Benchmark.solidGpuNs = Benchmark.cutoutGpuNs = Benchmark.translucentGpuNs = 0;
        }
    }

    @Test
    void vanillaTitanPassesAccumulateWorldAndTranslucentTimings() {
        var previous = SceneTelemetry.frameObserver();
        var previousCapture = Benchmark.terrainStageCapture;
        try {
            var telemetry = new BenchmarkTelemetry(true);
            telemetry.pass("World.Canvas", 30);
            telemetry.pass("Titan.VisBuffer", 250);
            telemetry.pass("Titan.VisBufferResolve", 180);
            telemetry.pass("Titan.DeferredLighting", 420);
            telemetry.pass("Titan.Translucent", 120);
            telemetry.pass("Titan.DisplayResolve", 90);
            assertEquals(1090, Benchmark.worldGpuNs);
            assertEquals(0, Benchmark.solidGpuNs);
            assertEquals(0, Benchmark.cutoutGpuNs);
            assertEquals(120, Benchmark.translucentGpuNs);
        } finally {
            SceneTelemetry.observeFrames(previous);
            Benchmark.terrainStageCapture = previousCapture;
            Benchmark.worldGpuNs = Benchmark.depthGpuNs = 0;
            Benchmark.solidGpuNs = Benchmark.cutoutGpuNs = Benchmark.translucentGpuNs = 0;
        }
    }
}
