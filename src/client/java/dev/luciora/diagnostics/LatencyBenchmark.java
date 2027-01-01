package dev.luciora.diagnostics;

import dev.luciora.diagnostics.LatencySample.Metric;
import java.io.BufferedWriter;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/** Render-thread capture; after completion only the export worker accesses the immutable run. */
public final class LatencyBenchmark {
    private static final int[] ORDER = {0, 1, 2, 2, 1, 0, 0, 1, 2};
    private static final String[] NAMES = {"OFF", "ON", "ON_BOOST"};
    private static final long SECOND = 1_000_000_000L;
    private static final long WARMUP = 10 * SECOND;
    private static final long SETTLE = 4 * SECOND;
    private static final long DURATION = 30 * SECOND;
    private static final long BLOCK = SETTLE + DURATION;
    private static final long END = WARMUP + ORDER.length * BLOCK;
    private static final int DELAY = 96;
    private static final int WIDTH = 4 + LatencySample.METRICS.length;
    private long start;
    private long resumeAt;
    private boolean paused;
    private long pausedElapsed;
    private final long generation;
    private final int limit;
    private final boolean vsync;
    private final int width;
    private final int height;
    // Fixed-size chunks avoid copying the entire run on the render thread.
    private static final int CHUNK = 8192;
    private final List<long[]> chunks = new ArrayList<>();
    private int count;
    private long nextId;
    private int skipped;

    public LatencyBenchmark(long now, long generation, long lastId, int limit, boolean vsync, int width, int height) {
        start = now;
        resumeAt = now;
        this.generation = generation;
        nextId = lastId + 1;
        this.limit = limit;
        this.vsync = vsync;
        this.width = width;
        this.height = height;
    }

    public boolean matches(long currentGeneration, int fps, boolean sync, int w, int h) {
        return generation == currentGeneration && limit == fps && vsync == sync && width == w && height == h;
    }

    private long elapsed(long now) {
        return paused ? pausedElapsed : Math.max(now, resumeAt) - start;
    }

    public void pause(long now, LatencyCollector collector) {
        if (paused) return;
        pausedElapsed = elapsed(now);
        paused = true;
        // The most recent frame may already contain the menu. Drain earlier samples before the ring wraps.
        drain(collector, collector.newest() - 1);
    }

    public void resume(long now, LatencyCollector collector) {
        if (!paused) return;
        paused = false;
        nextId = collector.newest() + 1;
        resumeAt = now + SETTLE;
        start = resumeAt - pausedElapsed;
    }

    public int mode(long now) {
        long t = elapsed(now);
        return t < WARMUP ? 0 : ORDER[(int) Math.min(ORDER.length - 1, (t - WARMUP) / BLOCK)];
    }

    public enum Stage { WARMUP, SETTLING, SAMPLING, COLLECTING }

    public record Progress(Stage stage, int block, long seconds) {}

    public Progress progress(long now) {
        long t = elapsed(now);
        if (t < WARMUP) return new Progress(Stage.WARMUP, 0, Math.ceilDiv(WARMUP - t, SECOND));
        if (t >= END) return new Progress(Stage.COLLECTING, ORDER.length, 0);
        long offset = (t - WARMUP) % BLOCK;
        int block = (int) ((t - WARMUP) / BLOCK + 1);
        if (offset < SETTLE || now < resumeAt) return new Progress(Stage.SETTLING, block, 0);
        return new Progress(Stage.SAMPLING, block, Math.ceilDiv(BLOCK - offset, SECOND));
    }

    /** Keep frames in the ring long enough for delayed or initially incomplete GPU reports. */
    public boolean capture(long now, LatencyCollector collector) {
        if (paused) return false;
        boolean done = elapsed(now) >= END + 2 * SECOND;
        drain(collector, collector.newest() - (done ? 0 : DELAY));
        return done;
    }

    private void drain(LatencyCollector collector, long last) {
        while (nextId <= last) {
            LatencySample frame = collector.get(nextId++);
            if (frame == null || frame.generation != generation || frame.timeNs < resumeAt) continue;
            long elapsed = frame.timeNs - start - WARMUP;
            if (elapsed < 0 || elapsed >= BLOCK * ORDER.length || elapsed % BLOCK < SETTLE) continue;
            int block = (int) (elapsed / BLOCK);
            if (frame.mode != ORDER[block] || !frame.input) {
                skipped++;
                continue;
            }
            int offset = (count % CHUNK) * WIDTH;
            if (offset == 0) chunks.add(new long[CHUNK * WIDTH]);
            long[] rows = chunks.get(count++ / CHUNK);
            rows[offset] = block;
            rows[offset + 1] = frame.id;
            rows[offset + 2] = frame.paced ? 1 : 0;
            rows[offset + 3] = frame.intervalUs;
            System.arraycopy(frame.us, 0, rows, offset + 4, frame.us.length);
        }
    }

    public record Result(Path directory, double offMs, double onMs, double boostMs) {
        public String summary() {
            return String.format(Locale.ROOT, "Input to GPU P50 (ms): OFF %s, ON %s, BOOST %s", display(offMs), display(onMs), display(boostMs));
        }

        private static String display(double n) {
            return Double.isFinite(n) ? value(n) : "N/A";
        }
    }

    private static String value(double n) {
        return Double.isFinite(n) ? String.format(Locale.ROOT, "%.4f", n) : "null";
    }

    private long field(int row, int column) {
        return chunks.get(row / CHUNK)[row % CHUNK * WIDTH + column];
    }

    private LatencyStatistics stats(int mode, Metric metric, long[] scratch) {
        int n = 0;
        for (int i = 0; i < count; i++) {
            long duration = field(i, 4 + metric.ordinal());
            if (ORDER[(int) field(i, 0)] == mode && duration >= 0) scratch[n++] = duration;
        }
        return LatencyStatistics.summarize(scratch, n);
    }

    public Result export(Path directory, String backend) throws IOException {
        if (!backend.matches("[A-Z0-9_]+")) throw new IllegalArgumentException("Invalid backend name");
        Files.createDirectories(directory);
        try (BufferedWriter out = Files.newBufferedWriter(directory.resolve("frames.csv"))) {
            out.write("round,block,mode,generation,frame_id,driver_paced,minimum_interval_us");
            for (Metric metric : LatencySample.METRICS) out.write("," + metric.name().toLowerCase(Locale.ROOT) + "_us");
            out.newLine();
            for (int i = 0; i < count; i++) {
                int block = (int) field(i, 0);
                out.write((block / 3 + 1) + "," + (block + 1) + "," + NAMES[ORDER[block]] + "," + generation);
                for (int j = 1; j < WIDTH; j++) {
                    out.write(',');
                    if (field(i, j) >= 0) out.write(Long.toString(field(i, j)));
                }
                out.newLine();
            }
        }
        StringBuilder json = new StringBuilder("{\n  \"backend\": \"").append(backend).append("\",\n  \"width\": ").append(width).append(", \"height\": ").append(height)
                .append(", \"vsync\": ").append(vsync).append(", \"fpsSetting\": ").append(limit)
                .append(", \"skipped\": ").append(skipped)
                .append(", \"warmupSeconds\": 10, \"settleSeconds\": 4, \"secondsPerBlock\": 30, \"rounds\": 3,\n  \"modes\": {");
        long[] scratch = new long[count];
        double[] medians = new double[3];
        double[] baseline = new double[3];
        for (int mode = 0; mode < 3; mode++) {
            int frames = 0;
            int paced = 0;
            for (int i = 0; i < count; i++) {
                if (ORDER[(int) field(i, 0)] == mode) {
                    frames++;
                    paced += (int) field(i, 2);
                }
            }
            if (mode > 0) json.append(',');
            json.append("\n    \"").append(NAMES[mode]).append("\": {\"frames\": ").append(frames).append(", \"paced\": ").append(paced);
            for (Metric metric : LatencySample.METRICS) {
                LatencyStatistics stat = stats(mode, metric, scratch);
                json.append(",\n      \"").append(metric).append("\": {\"count\": ").append(stat.count())
                        .append(", \"meanMs\": ").append(value(stat.mean())).append(", \"p50Ms\": ").append(value(stat.p50()))
                        .append(", \"p95Ms\": ").append(value(stat.p95())).append(", \"p99Ms\": ").append(value(stat.p99())).append('}');
                if (metric == Metric.FRAME_INTERVAL) {
                    json.append(", \"fps\": ").append(value(1000 / stat.mean()));
                    int slowCount = Math.ceilDiv(stat.count(), 100);
                    double slowUs = 0;
                    for (int i = stat.count() - slowCount; i < stat.count(); i++) slowUs += scratch[i];
                    json.append(", \"onePercentLowFps\": ").append(value(1_000_000.0 * slowCount / slowUs));
                }
                if (metric == Metric.INPUT_TO_GPU) {
                    json.append(", \"inputCoveragePercent\": ").append(value(100.0 * stat.count() / frames));
                    medians[mode] = stat.p50();
                    double[] values = {stat.p50(), stat.p95(), stat.p99()};
                    if (mode == 0) baseline = values;
                    else {
                        String[] names = {"p50", "p95", "p99"};
                        for (int i = 0; i < values.length; i++) {
                            double reduction = baseline[i] - values[i];
                            json.append(", \"").append(names[i]).append("SavedMs\": ").append(value(reduction));
                            json.append(", \"").append(names[i]).append("SavedPercent\": ").append(value(reduction * 100 / baseline[i]));
                        }
                    }
                }
            }
            json.append('}');
        }
        Files.writeString(directory.resolve("summary.json"), json.append("\n  }\n}\n"));
        return new Result(directory, medians[0], medians[1], medians[2]);
    }
}
