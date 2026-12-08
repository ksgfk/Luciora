package dev.luciora.harness.benchmark;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.commands.GpuQueryPool;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import net.minecraft.client.renderer.oit.OitStage;

public final class ReferenceTerrainTiming implements AutoCloseable {
    private static final int SAMPLE_STRIDE = 4;

    private record Sample(long elapsed, long cpuFrame, long cpuPrepare, long cpuOpaque, long cpuTranslucent,
                          long gpuFrame, long gpuPrepare, long gpuOpaque, long gpuTranslucent) {}

    private final List<Sample> samples = new ArrayList<>();
    private final long[] cpuStages;
    private final long[] gpuStages;
    private final int queryCount;
    private GpuQueryPool queryPool;
    private CommandEncoder encoder;
    private float timestampPeriod;
    private int candidateFrames;
    private int marks;
    private boolean pending;
    private long routeElapsed;
    private long cpuStart;
    private long cpuFrame;

    ReferenceTerrainTiming(boolean oit) {
        int stages = 2 + (oit ? OitStage.values().length : 1);
        cpuStages = new long[stages];
        gpuStages = new long[stages];
        queryCount = 2 * stages;
    }

    void beginFrame(long elapsed) {
        if (++candidateFrames % SAMPLE_STRIDE != 0) return;
        if (pending) throw new IllegalStateException("Terrain timing query is still pending");
        var device = RenderSystem.getDevice();
        if (queryPool == null) {
            timestampPeriod = device.getDeviceInfo().timestampPeriod();
            queryPool = device.createTimestampQueryPool(queryCount);
        }
        encoder = device.createCommandEncoder();
        marks = 0;
        routeElapsed = elapsed;
        cpuStart = System.nanoTime();
    }

    public long beginTerrain() {
        if (encoder == null) return 0;
        if (marks >= queryCount) throw new IllegalStateException("Too many terrain intervals in the frame");
        encoder.writeTimestamp(queryPool, marks++);
        return System.nanoTime();
    }

    public void endTerrain(long started) {
        if (started == 0) return;
        cpuStages[marks / 2] = System.nanoTime() - started;
        encoder.writeTimestamp(queryPool, marks++);
    }

    public void endFrame() {
        if (encoder == null) return;
        cpuFrame = System.nanoTime() - cpuStart;
        encoder = null;
        pending = true;
    }

    public void completeFrame(long gpuFrame) {
        if (!pending) return;
        pending = false;
        if (marks != queryCount) return;
        // The enclosing vanilla end timestamp completes after these writes on the same queue.
        var timestamps = queryPool.getValues(0, queryCount);
        long previous = 0;
        for (var timestamp : timestamps) {
            long value = timestamp.orElseThrow(() -> new IllegalStateException("Terrain query unavailable after the frame timestamp"));
            if (value < previous) throw new IllegalStateException("Terrain timestamps are out of order");
            previous = value;
        }
        for (int stage = 0; stage < gpuStages.length; stage++) {
            long start = timestamps[2 * stage].getAsLong();
            long end = timestamps[2 * stage + 1].getAsLong();
            gpuStages[stage] = Math.round((end - start) * (double)timestampPeriod);
        }
        long cpuTranslucent = 0;
        long gpuTranslucent = 0;
        for (int stage = 2; stage < cpuStages.length; stage++) {
            cpuTranslucent += cpuStages[stage];
            gpuTranslucent += gpuStages[stage];
        }
        if (cpuStages[0] + cpuStages[1] + cpuTranslucent > cpuFrame || gpuStages[0] + gpuStages[1] + gpuTranslucent > gpuFrame) {
            throw new IllegalStateException("Terrain time exceeds its enclosing frame");
        }
        samples.add(new Sample(routeElapsed, cpuFrame, cpuStages[0], cpuStages[1], cpuTranslucent, gpuFrame, gpuStages[0], gpuStages[1], gpuTranslucent));
    }

    int write(Path directory) throws IOException {
        try (var writer = Files.newBufferedWriter(directory.resolve("vanilla-terrain-timing.csv"))) {
            writer.write("elapsedNs,cpuFrameNs,cpuTerrainPrepareNs,cpuTerrainOpaqueNs,cpuTerrainTranslucentNs,gpuFrameNs,gpuTerrainPrepareNs,gpuTerrainOpaqueNs,gpuTerrainTranslucentNs\n");
            for (var sample : samples) {
                writer.write(sample.elapsed + "," + sample.cpuFrame + "," + sample.cpuPrepare + "," + sample.cpuOpaque + "," +
                             sample.cpuTranslucent + "," + sample.gpuFrame + "," + sample.gpuPrepare + "," + sample.gpuOpaque + "," +
                             sample.gpuTranslucent + "\n");
            }
        }
        return samples.size();
    }

    @Override
    public void close() {
        if (queryPool != null) {
            queryPool.close();
            queryPool = null;
        }
    }
}
