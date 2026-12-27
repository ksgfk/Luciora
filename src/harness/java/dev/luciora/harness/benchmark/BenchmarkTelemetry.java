package dev.luciora.harness.benchmark;

import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import dev.luciora.diagnostics.LucioraTelemetry;
import dev.luciora.diagnostics.SceneTelemetry;

import java.lang.foreign.MemorySegment;

/**
 * Loaded only when the production mod is present.
 */
final class BenchmarkTelemetry implements SceneTelemetry.FrameObserver, LucioraTelemetry.TelemetryListener {
    private final boolean nativeMode;
    private final boolean sodium;
    private final boolean exclusive = Boolean.getBoolean("luciora.harness.exclusive");
    private long uploadStart;
    private long start;
    private long previous;

    BenchmarkTelemetry(boolean nativeMode, boolean sodium) {
        this.nativeMode = nativeMode;
        this.sodium = sodium;
        SceneTelemetry.observeFrames(this);
        if (Boolean.getBoolean("luciora.harness.timings")) {
            LucioraTelemetry.setListener(this);
        }
    }

    @Override
    public void onTapeRecycle(LucioraTelemetry.TapeRecycle result) {
        switch (result) {
            case POOLED -> Benchmark.tapePooled++;
            case FULL -> Benchmark.tapeFull++;
            case BYTES -> Benchmark.tapeBytesRejected++;
            case REFERENCES -> Benchmark.tapeRefsRejected++;
        }
    }

    @Override
    public void onTerrainStaged(long bytes, long reserveNs, long copyNs, boolean pooled, long poolBytes) {
        BenchmarkCounters.staged(bytes, reserveNs, copyNs, pooled, poolBytes);
    }

    @Override
    public void onTerrainLock(boolean drain, long waitNs) {
        BenchmarkCounters.lockWait(drain, waitNs);
    }

    @Override
    public void onTerrainWrite(long elapsedNs) {
        BenchmarkCounters.residentWrite += elapsedNs;
    }

    @Override
    public void onTerrainIndices(long indexBytes, long orderBytes, long elapsedNs) {
        Benchmark.translucentIndexBytes += indexBytes;
        Benchmark.translucentOrderBytes += orderBytes;
        Benchmark.translucentUploadNs += elapsedNs;
    }

    @Override
    public void onTerrainReleased(long bytes, long elapsedNs, boolean closedArena) {
        BenchmarkCounters.released(bytes, elapsedNs, closedArena);
    }

    @Override
    public void uploading() {
        if (exclusive) {
            uploadStart = System.nanoTime();
        }
    }

    @Override
    public void geometryReady() {
        if (exclusive) {
            BenchmarkCounters.geometryUploaded();
        }
    }

    @Override
    public void uploaded() {
        if (exclusive) {
            BenchmarkCounters.uploaded(uploadStart);
        }
    }

    @Override
    public void extracting() {
        start = System.nanoTime();
    }

    @Override
    public void extracted(int sections, long faces, int heaps) {
        Benchmark.extract = System.nanoTime() - start;
        Benchmark.extractedFrame = true;
        Benchmark.sections = sections;
        Benchmark.faces = faces;
        Benchmark.heaps = heaps;
    }

    @Override
    public void submitting() {
        start = System.nanoTime();
    }

    @Override
    public void submitted(long errors) {
        Benchmark.submit = System.nanoTime() - start;
        Benchmark.submittedFrame = true;
        if (errors != 0) {
            throw new IllegalStateException("Frame resource violation");
        }
        var stats = SceneTelemetry.latest();
        if (nativeMode && SceneTelemetry.sceneSinkActive()) {
            if (stats == null || stats.frame() <= previous || stats.accepted() != stats.frame() || stats.errors() != 0 || stats.heaps() != Benchmark.heaps || stats.sections() != Benchmark.sections || stats.faces() != Benchmark.faces) {
                throw new IllegalStateException("Native telemetry mismatch " + stats);
            }
            previous = stats.frame();
            Benchmark.rigid = stats.rigidQuads();
            Benchmark.particles = stats.particleQuads();
            Benchmark.fallback = stats.fallbackQuads();
            Benchmark.opaque = stats.opaque();
        } else if (stats != null) {
            throw new IllegalStateException("Unexpected native receiver");
        }
    }

    @Override
    public boolean isMeasuring() {
        return true;
    }

    @Override
    public long syncWaitStart() {
        return System.nanoTime();
    }

    @Override
    public void syncWaitEnd(long startNs) {
        Benchmark.syncNs += System.nanoTime() - startNs;
    }

    @Override
    public void onBatchSubmitted(Object renderer, long sequence, long javaPrepareNs, long nativeCallNs) {
        Benchmark.enqueueNs += javaPrepareNs + nativeCallNs;
        TerrainTimings.submitted(sequence);
    }

    // Completion belongs to a retired sequence. Only compare totals over a window.
    @Override
    public void retired(MemorySegment record) {
        TerrainTimings.retired(record.get(JAVA_LONG, 0));
        if ((record.get(JAVA_INT, 8) & 1) != 0) {
            Benchmark.gpuBatches++;
            Benchmark.gpuNs += record.get(JAVA_LONG, 16);
        }
        Benchmark.terrainMdi += record.get(JAVA_LONG, 88);
        Benchmark.terrainRecords += record.get(JAVA_LONG, 80);
        Benchmark.terrainUpload += record.get(JAVA_LONG, 56);
        Benchmark.terrainPlanNs += record.get(JAVA_LONG, 216);
        Benchmark.terrainRecordNs += record.get(JAVA_LONG, 224);
        Benchmark.depthPlanNs += record.get(JAVA_LONG, 232);
        Benchmark.depthRecordNs += record.get(JAVA_LONG, 240);
        Benchmark.depthCalls += record.get(JAVA_LONG, 248);
        Benchmark.depthRecords += record.get(JAVA_LONG, 256);
        Benchmark.gpuRigidQuads += record.get(JAVA_LONG, 264);
        Benchmark.gpuParticleQuads += record.get(JAVA_LONG, 272);
        Benchmark.solidIndices += record.get(JAVA_LONG, 280);
        Benchmark.cutoutIndices += record.get(JAVA_LONG, 288);
        Benchmark.solidRecords += record.get(JAVA_LONG, 296);
        Benchmark.cutoutRecords += record.get(JAVA_LONG, 304);
        Benchmark.translucentIndices += record.get(JAVA_LONG, 312);
        Benchmark.translucentRecords += record.get(JAVA_LONG, 320);
        Benchmark.translucentMdi += record.get(JAVA_LONG, 328);
        Benchmark.waitNs += record.get(JAVA_LONG, 24);
        Benchmark.prepareNs += record.get(JAVA_LONG, 32);
        Benchmark.rdgNs += record.get(JAVA_LONG, 40);
        Benchmark.presentNs += record.get(JAVA_LONG, 48);
        Benchmark.drawCalls += record.get(JAVA_LONG, 88) + record.get(JAVA_LONG, 96);
        Benchmark.bindCalls += record.get(JAVA_LONG, 104);
        Benchmark.stagingCapacity = Math.max(Benchmark.stagingCapacity, record.get(JAVA_LONG, 192));
        Benchmark.dynamicCapacity = Math.max(Benchmark.dynamicCapacity, record.get(JAVA_LONG, 208));
    }

    @Override
    public void pass(String name, long ns) {
        if (name.startsWith("World.") || name.startsWith("Titan.")) {
            Benchmark.worldGpuNs += ns;
            // Sodium can share one raster pass across layers. Only its inline pairs identify the boundaries.
            if (!sodium) {
                switch (name) {
                    case "World.Solid" -> Benchmark.solidGpuNs += ns;
                    case "World.Cutout" -> Benchmark.cutoutGpuNs += ns;
                    case "World.Translucent", "Titan.Translucent" -> Benchmark.translucentGpuNs += ns;
                    default -> {
                    }
                }
            }
        } else if (name.startsWith("Depth.")) {
            Benchmark.depthGpuNs += ns;
        }
    }
}
