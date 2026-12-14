package dev.luciora.harness.benchmark;

import com.google.gson.JsonObject;
import dev.luciora.harness.LucioraHarnessBridge;
import it.unimi.dsi.fastutil.longs.Long2ObjectOpenHashMap;
import java.io.IOException;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.TreeMap;
import java.util.function.IntToLongFunction;
/** Chunked storage for opt-in sampling; sorting and file output happen after the measured route. */
final class BenchmarkMeasurements {
    static final String[] COLUMNS = {"elapsedNs", "clientFrameIntervalNs", "renderWallNs", "coarseRenderThreadCpuNs",
                                     "javaPrepareNs", "nativeCallNs", "nativeWaitNs", "nativePrepareNs", "nativeRdgRunNs", "nativePresentNs",
                                     "terrainUploadBytes", "textureUploadBytes", "sceneUploadBytes",
                                     "terrainDrawRecords", "terrainDrawCalls", "sceneDrawCalls", "geometryAndPostBindCalls",
                                     "terrainVertexCapacityBytes", "terrainIndexCapacityBytes", "terrainAllocatedBytes", "nativeSyncWaitNs",
                                     "inputSampleHostNs", "presentStartHostNs", "inputToPresentNs", "driverRenderQueueNs", "driverPcLatencyNs"};
    private static final int INPUT_SAMPLE = 21, PRESENT_START = 22, INPUT_TO_PRESENT = 23, DRIVER_QUEUE = 24, DRIVER_PC = 25;
    private static final class Column {
        private static final int CHUNK = 4096;
        private final int capacity;
        private final long initial;
        private final long[][] chunks;

        Column(int capacity) {
            this(capacity, 0);
        }
        Column(int capacity, long initial) {
            this.initial = initial;
            this.capacity = capacity;
            chunks = new long[Math.ceilDiv(capacity, CHUNK)][];
        }
        long get(int row) {
            var chunk = chunks[row / CHUNK];
            return chunk == null ? initial : chunk[row % CHUNK];
        }
        void set(int row, long value) {
            int index = row / CHUNK;
            if (chunks[index] == null) {
                chunks[index] = new long[Math.min(CHUNK, capacity - index * CHUNK)];
                if (initial != 0)
                    Arrays.fill(chunks[index], initial);
            }
            chunks[index][row % CHUNK] = value;
        }
    }

    private final Column[] frames = new Column[COLUMNS.length];
    private final Column gpu;
    private final Column completeGpu;
    private final TreeMap<String, Column> passes = new TreeMap<>();
    private static final String[] SLOT_COLUMNS = {"frame", "sequence", "slot", "linearInitialBytes", "linearOverflowCalls",
                                                  "linearOverflowBytes", "scratchGrowthCalls", "scratchGrowthBytes", "stagingUsedBytes", "stagingCapacityBytes", "dynamicUsedBytes", "dynamicCapacityBytes"};
    private static final int SLOT_ROWS = 1024;
    private final ArrayList<long[]> slotPages = new ArrayList<>();
    private int slotSamples;
    private static final class FrameSamples {
        final int row;
        int expected, received;
        boolean missingGpu;
        long gpu;
        FrameSamples(int row) {
            this.row = row;
        }
    }
    private FrameSamples currentSamples;
    private final Long2ObjectOpenHashMap<FrameSamples> batchRows = new Long2ObjectOpenHashMap<>();

    private int frameCount, gpuCount;
    BenchmarkMeasurements(int capacity) {
        Arrays.setAll(frames, i -> new Column(capacity, i == DRIVER_PC || i == DRIVER_QUEUE ? -1 : 0));
        gpu = new Column(capacity);
        completeGpu = new Column(capacity);
    }
    void frame(long elapsed, long interval, long wall, long cpu, long[] nativeTimes, long inputSample) {
        if (frameCount == gpu.capacity)
            throw new IllegalStateException("Benchmark frame storage exhausted");
        frames[0].set(frameCount, elapsed);
        frames[1].set(frameCount, interval);
        frames[2].set(frameCount, wall);
        frames[3].set(frameCount, cpu);
        for (int i = 0; i < nativeTimes.length; i++) {
            if (currentSamples == null || currentSamples.received == 0 || i < 2 || i > 15)
                frames[4 + i].set(frameCount, nativeTimes[i]);
        }
        frames[INPUT_SAMPLE].set(frameCount, inputSample);
        ++frameCount;
        if (currentSamples != null)
            complete(currentSamples);
        currentSamples = null;
    }
    void expect(long sequence) {
        if (currentSamples == null)
            currentSamples = new FrameSamples(frameCount);
        currentSamples.expected++;
        batchRows.put(sequence, currentSamples);
    }
    void receive(MemorySegment record) {
        var row = batchRows.remove(record.get(ValueLayout.JAVA_LONG, 0));
        if (row == null)
            return;
        batch(row.row, record);
        if ((record.get(ValueLayout.JAVA_INT, 8) & 1) == 0)
            row.missingGpu = true;
        else
            row.gpu += record.get(ValueLayout.JAVA_LONG, 16);
        ++row.received;
        complete(row);
    }
    private void complete(FrameSamples row) {
        if (row.row < frameCount && row.received == row.expected && !row.missingGpu) {
            gpu(row.gpu);
            completeGpu.set(row.row, 1);
        }
    }
    void batch(int row, MemorySegment record) {
        LucioraHarnessBridge.readGpuPasses(record, (name, nanos) -> {
            var column = passes.computeIfAbsent(name, key -> new Column(gpu.capacity, -1));
            column.set(row, Math.addExact(Math.max(0, column.get(row)), nanos));
        });
        for (int column = 6; column <= 19; ++column) {
            long value = record.get(ValueLayout.JAVA_LONG, 24L + (column - 6) * 8L);
            frames[column].set(row, column <= 16 ? Math.max(0, frames[column].get(row)) + value : value);
        }
        if ((record.get(ValueLayout.JAVA_INT, 8) & 2) != 0) {
            frames[DRIVER_QUEUE].set(row, record.get(ValueLayout.JAVA_LONG, 224));
            frames[DRIVER_PC].set(row, record.get(ValueLayout.JAVA_LONG, 232));
        }
        long present = record.get(ValueLayout.JAVA_LONG, 216);
        if (present != 0)
            frames[PRESENT_START].set(row, present);
        int index = slotSamples % SLOT_ROWS;
        if (index == 0)
            slotPages.add(new long[SLOT_ROWS * SLOT_COLUMNS.length]);
        int start = index * SLOT_COLUMNS.length;
        var page = slotPages.getLast();
        page[start] = row;
        page[start + 1] = record.get(ValueLayout.JAVA_LONG, 0);
        for (int field = 2; field < SLOT_COLUMNS.length; ++field)
            page[start + field] = record.get(ValueLayout.JAVA_LONG, 136L + 8L * (field - 2));
        ++slotSamples;
    }

    private long slotValue(int sample, int column) {
        return slotPages.get(sample / SLOT_ROWS)[(sample % SLOT_ROWS) * SLOT_COLUMNS.length + column];
    }
    void gpu(long nanos) {
        if (nanos < 0 || gpuCount == gpu.capacity)
            throw new IllegalStateException("Invalid or excessive GPU samples");
        gpu.set(gpuCount++, nanos);
    }
    static JsonObject distribution(long[] values, int count) {
        return distribution(values, count, true);
    }
    static JsonObject distribution(long[] values, int count, boolean nanos) {
        return distribution(i -> values[i], count, nanos);
    }
    private static JsonObject distribution(IntToLongFunction values, int count, boolean nanos) {
        var result = new JsonObject();
        long[] valid = new long[count];
        int size = 0;
        for (int i = 0; i < count; i++) {
            long value = values.applyAsLong(i);
            if (value >= 0)
                valid[size++] = value;
        }
        result.addProperty("samples", size);
        if (size == 0)
            return result;
        Arrays.sort(valid, 0, size);
        double scale = nanos ? 1e6 : 1;
        String suffix = nanos ? "Ms" : "";
        result.addProperty("p50" + suffix, valid[(int)Math.ceil(size * .5) - 1] / scale);
        result.addProperty("p95" + suffix, valid[(int)Math.ceil(size * .95) - 1] / scale);
        result.addProperty("p99" + suffix, valid[(int)Math.ceil(size * .99) - 1] / scale);
        result.addProperty("max" + suffix, valid[size - 1] / scale);
        if (!nanos) {
            long total = 0;
            for (int i = 0; i < size; i++)
                total = Math.addExact(total, valid[i]);
            result.addProperty("sum", total);
        }
        return result;
    }
    JsonObject finish(Path directory) throws IOException {
        var result = new JsonObject();
        for (int row = 0; row < frameCount; row++) {
            long input = frames[INPUT_SAMPLE].get(row), present = frames[PRESENT_START].get(row);
            frames[INPUT_TO_PRESENT].set(row, input > 0 && present >= input ? present - input : -1);
        }
        for (int i = 1; i < COLUMNS.length; i++)
            if (i != 3 && i != INPUT_SAMPLE && i != PRESENT_START)
                result.add(COLUMNS[i], distribution(frames[i] ::get, frameCount, COLUMNS[i].endsWith("Ns")));
        long cpu = 0;
        for (int i = 0; i < frameCount; i++)
            cpu += Math.max(0, frames[3].get(i));
        result.addProperty("coarseRenderThreadCpuTotalNs", cpu);
        result.add("gpuFrameNs", distribution(gpu::get, gpuCount, true));
        if (!passes.isEmpty()) {
            var timings = new JsonObject();
            try (var writer = Files.newBufferedWriter(directory.resolve("gpu-passes.csv"))) {
                writer.write("frame");
                for (var entry : passes.entrySet()) {
                    writer.write(",\"" + entry.getKey().replace("\"", "\"\"") + "\"");
                    var column = entry.getValue();
                    timings.add(entry.getKey(), distribution(i -> completeGpu.get(i) == 1 ? column.get(i) : -1, frameCount, true));
                }
                writer.newLine();
                for (int row = 0; row < frameCount; ++row) {
                    writer.write(Integer.toString(row));
                    for (var column : passes.values()) {
                        writer.write(',');
                        writer.write(Long.toString(completeGpu.get(row) == 1 ? column.get(row) : -1));
                    }
                    writer.newLine();
                }
            }
            result.add("gpuPassNs", timings);
        }
        if (slotSamples > 0) {
            result.add("linearOverflowCallsPerBatch", distribution(i -> slotValue(i, 4), slotSamples, false));
            try (var writer = Files.newBufferedWriter(directory.resolve("frame-slot-memory.csv"))) {
                writer.write(String.join(",", SLOT_COLUMNS));
                writer.newLine();
                for (int sample = 0; sample < slotSamples; ++sample) {
                    for (int field = 0; field < SLOT_COLUMNS.length; ++field) {
                        if (field > 0)
                            writer.write(',');
                        writer.write(Long.toString(slotValue(sample, field)));
                    }
                    writer.newLine();
                }
            }
        }
        try (var writer = Files.newBufferedWriter(directory.resolve("frames.csv"))) {
            writer.write(String.join(",", COLUMNS));
            writer.newLine();
            for (int row = 0; row < frameCount; row++) {
                for (int column = 0; column < COLUMNS.length; column++) {
                    if (column != 0)
                        writer.write(',');
                    writer.write(Long.toString(frames[column].get(row)));
                }
                writer.newLine();
            }
        }
        try (var writer = Files.newBufferedWriter(directory.resolve("gpu.csv"))) {
            writer.write("gpuFrameNs\n");
            for (int i = 0; i < gpuCount; i++) {
                writer.write(Long.toString(gpu.get(i)));
                writer.newLine();
            }
        }
        return result;
    }
}
