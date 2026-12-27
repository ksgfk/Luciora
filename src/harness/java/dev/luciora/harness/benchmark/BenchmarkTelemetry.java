package dev.luciora.harness.benchmark;

import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import dev.luciora.diagnostics.LucioraTelemetry;
import dev.luciora.diagnostics.SceneTelemetry;

import java.lang.foreign.MemorySegment;
import java.util.Arrays;

/**
 * Loaded only when the production mod is present.
 */
final class BenchmarkTelemetry implements SceneTelemetry.FrameObserver, SceneTelemetry.TerrainObserver, LucioraTelemetry.TelemetryListener {
    private final boolean nativeMode;
    private final boolean sodium;
    private final boolean exclusive = Boolean.getBoolean("luciora.harness.exclusive");
    private long uploadStart;
    private long start;
    private long previous;
    private boolean capturingStages;
    private long[] latestResident = new long[0];
    private int[] latestResidentMasks = new int[0];
    private int latestResidentCount;
    private long[] latestVisible = new long[0];
    private int[] latestVisibleMasks = new int[0];
    private int latestVisibleCount;
    private int latestInvalidVisibleIds;
    private int latestManagedMask;
    private boolean latestTracksUnmanaged;
    private int latestRenderedMask;
    private final int[] latestUnmanagedDraws = new int[3];

    BenchmarkTelemetry(boolean nativeMode, boolean sodium) {
        this.nativeMode = nativeMode;
        this.sodium = sodium;
        SceneTelemetry.observeFrames(this);
        if (!sodium) {
            Benchmark.terrainStageCapture = this::setStageCapture;
        }
        if (Boolean.getBoolean("luciora.harness.timings")) {
            LucioraTelemetry.setListener(this);
        }
    }

    private void setStageCapture(boolean enabled) {
        capturingStages = enabled;
        Benchmark.stageCapturedFrame = false;
        SceneTelemetry.observeTerrain(enabled ? this : null);
        if (!enabled) {
            latestResidentCount = 0;
            latestVisibleCount = 0;
            latestInvalidVisibleIds = 0;
            latestManagedMask = 0;
            latestTracksUnmanaged = false;
            latestRenderedMask = 0;
            Arrays.fill(latestUnmanagedDraws, 0);
        }
    }

    @Override
    public void extractedTerrain(long[] resident, int[] residentLayerMasks, int residentCount,
                                 long[] visible, int[] visibleLayerMasks, int visibleCount,
                                 int invalidVisibleIds) {
        if (!capturingStages) {
            return;
        }
        latestResident = Arrays.copyOf(resident, residentCount);
        latestResidentMasks = Arrays.copyOf(residentLayerMasks, residentCount);
        latestResidentCount = residentCount;
        latestVisible = Arrays.copyOf(visible, visibleCount);
        latestVisibleMasks = Arrays.copyOf(visibleLayerMasks, visibleCount);
        latestVisibleCount = visibleCount;
        latestInvalidVisibleIds = invalidVisibleIds;
        latestRenderedMask = 0;
        Arrays.fill(latestUnmanagedDraws, 0);
    }

    @Override
    public void managedMask(int mask, boolean tracksUnmanaged) {
        if (capturingStages) {
            latestManagedMask = mask;
            latestTracksUnmanaged = tracksUnmanaged;
        }
    }

    @Override
    public void renderedTerrainLayer(int layerOrdinal) {
        if (capturingStages && layerOrdinal >= 0 && layerOrdinal < 3) {
            latestRenderedMask |= 1 << layerOrdinal;
        }
    }

    @Override
    public void renderedUnmanagedLayer(int layerOrdinal, int sectionDraws) {
        if (capturingStages && layerOrdinal >= 0 && layerOrdinal < 3 && sectionDraws > 0) {
            latestUnmanagedDraws[layerOrdinal] += sectionDraws;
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
        if (capturingStages) {
            Benchmark.stageResident = latestResident;
            Benchmark.stageResidentMasks = latestResidentMasks;
            Benchmark.stageResidentCount = latestResidentCount;
            Benchmark.stageVisible = latestVisible;
            Benchmark.stageVisibleMasks = latestVisibleMasks;
            Benchmark.stageVisibleCount = latestVisibleCount;
            Benchmark.stageInvalidVisibleIds = latestInvalidVisibleIds;
            Benchmark.stageManagedMask = latestManagedMask;
            Benchmark.stageTracksUnmanaged = latestTracksUnmanaged;
            Benchmark.stageRenderedMask = latestRenderedMask;
            System.arraycopy(latestUnmanagedDraws, 0, Benchmark.stageUnmanagedDraws, 0, 3);
            Benchmark.stageCapturedFrame = true;
        }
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
