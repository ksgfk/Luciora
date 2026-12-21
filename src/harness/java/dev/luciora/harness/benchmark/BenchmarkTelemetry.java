package dev.luciora.harness.benchmark;

import dev.luciora.diagnostics.SceneTelemetry;

/** Loaded only when the production mod is present. */
final class BenchmarkTelemetry implements SceneTelemetry.FrameObserver {
    private final boolean nativeMode;
    private long start;
    private long previous;

    BenchmarkTelemetry(boolean nativeMode) {
        this.nativeMode = nativeMode;
        SceneTelemetry.observeFrames(this);
    }

    @Override
    public void extracting() {
        start = System.nanoTime();
    }

    @Override
    public void extracted(int sections, long faces, int heaps, int tagPages) {
        Benchmark.extract = System.nanoTime() - start;
        Benchmark.sections = sections;
        Benchmark.faces = faces;
        Benchmark.heaps = heaps;
        Benchmark.pages = tagPages;
    }

    @Override
    public void submitting() {
        start = System.nanoTime();
    }

    @Override
    public void submitted(long errors) {
        Benchmark.submit = System.nanoTime() - start;
        if (errors != 0) {
            throw new IllegalStateException("Frame resource violation");
        }
        var stats = SceneTelemetry.latest();
        if (nativeMode) {
            if (stats == null || stats.frame() <= previous || stats.accepted() != stats.frame() || stats.errors() != 0
                    || stats.heaps() != Benchmark.heaps || stats.sections() != Benchmark.sections || stats.faces() != Benchmark.faces) {
                throw new IllegalStateException("Native telemetry mismatch " + stats);
            }
            previous = stats.frame();
        } else if (stats != null) {
            throw new IllegalStateException("Unexpected native receiver");
        }
    }
}
