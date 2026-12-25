package dev.luciora.harness.benchmark;

import com.google.gson.Gson;
import dev.luciora.harness.benchmark.BenchmarkCounters.Snapshot;

import java.io.IOException;
import java.io.UncheckedIOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;

import jdk.jfr.Event;
import jdk.jfr.Name;
import jdk.jfr.StackTrace;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.InactivityFpsLimit;
import net.minecraft.client.Minecraft;
import net.minecraft.world.level.gamerules.GameRules;
import net.minecraft.world.level.storage.LevelResource;
import net.minecraft.world.phys.Vec3;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

/**
 * Driven once per main loop. All measured frames include presentation and client ticks.
 */
public final class Benchmark {
    private static final Logger LOGGER = LoggerFactory.getLogger("LucioraBenchmark");
    private static final long SECOND = 1_000_000_000L;
    private static Benchmark instance;
    static long extract;
    static long submit;
    static boolean extractedFrame;
    static boolean submittedFrame;
    static long faces;
    static long rigid;
    static long particles;
    static long fallback;
    static long opaque;
    static long compileNs;
    static long entitiesNs;
    static int compileCalls;
    static int entityCalls;
    static long syncNs;
    static long enqueueNs;
    static long gpuNs;
    static long gpuBatches;
    static long waitNs;
    static long prepareNs;
    static long rdgNs;
    static long presentNs;
    static long stagingCapacity;
    static long dynamicCapacity;
    static long drawCalls;
    static long bindCalls;
    static long tapePooled;
    static long tapeFull;
    static long tapeBytesRejected;
    static long tapeRefsRejected;
    static long worldGpuNs;
    static long solidGpuNs;
    static long cutoutGpuNs;
    static long translucentGpuNs;
    static long solidIndices;
    static long cutoutIndices;
    static long solidRecords;
    static long cutoutRecords;
    static long depthGpuNs;
    static long terrainMdi;
    static long translucentIndices;
    static long translucentRecords;
    static long translucentMdi;
    static long translucentIndexBytes;
    static long translucentOrderBytes;
    static long translucentUploadNs;
    static long terrainRecords;
    static long terrainUpload;
    static long terrainPlanNs;
    static long terrainRecordNs;
    static long depthPlanNs;
    static long depthRecordNs;
    static long depthCalls;
    static long depthRecords;
    static long gpuRigidQuads;
    static long gpuParticleQuads;
    static int sections;
    static int heaps;

    public static void model(long elapsed) {
        compileNs += elapsed;
        compileCalls++;
    }

    public static void entity(long elapsed) {
        entitiesNs += elapsed;
        entityCalls++;
    }

    private enum Phase {OPEN, JOIN, COMMANDS, LOAD, REBUILD, STEADY, FLIGHT, DONE}

    private record Config(String save, String source, String mode, int distance, int simulation, int width, int height,
                          boolean improvedTransparency, List<String> commands, double[][] route, float yaw, float pitch,
                          int steadySeconds, int flightSeconds, boolean rebuildOnly) {
    }

    private record Results(int chunks, double rebuildWallMs, double confirmationMs, Snapshot rebuild, Snapshot steady,
                           Snapshot flight) {
    }

    private final Config config;
    private final Path directory;
    private final boolean production;
    private final Frames steady = new Frames();
    private final Frames flight = new Frames();
    private final Vec3[] points;
    private final double[] distances;
    private Phase phase = Phase.OPEN;
    private volatile boolean configured;
    private long lastChange;
    private long previousBuilds;
    private long previousUploads;
    private int chunks;
    private long started;
    private long nextLog;
    private long rebuilt;
    private Snapshot start;
    private Snapshot burst;
    private Snapshot stationary;
    private double confirmation;
    private int retries;

    public static void initialize(Path path) {
        try {
            instance = new Benchmark(path);
        } catch (IOException error) {
            throw new UncheckedIOException(error);
        }
    }

    private Benchmark(Path path) throws IOException {
        config = new Gson().fromJson(Files.readString(path), Config.class);
        directory = path.toAbsolutePath().getParent();
        var loader = FabricLoader.getInstance();
        production = loader.isModLoaded("luciora");
        boolean nativeMode = System.getProperty("luciora.native.dir") != null;
        if (production != !config.mode.equals("reference") || nativeMode != config.mode.equals("luciora-native") || loader.isModLoaded("sodium") != config.source.equals("sodium")) {
            throw new IllegalStateException("Incorrect benchmark classpath");
        }
        if (production) {
            new BenchmarkTelemetry(nativeMode, config.source.equals("sodium"));
        }
        BenchmarkCounters.enable();
        points = new Vec3[config.route.length];
        distances = new double[points.length];
        for (int i = 0; i < points.length; i++) {
            double[] point = config.route[i];
            points[i] = new Vec3(point[0], point[1], point[2]);
            if (i > 0) {
                distances[i] = distances[i - 1] + points[i].distanceTo(points[i - 1]);
            }
        }
    }

    public static void frame(Minecraft client) {
        if (instance != null) {
            try {
                instance.advance(client, System.nanoTime());
                extract = 0;
                submit = 0;
                extractedFrame = false;
                submittedFrame = false;
            } catch (IOException error) {
                throw new UncheckedIOException(error);
            }
        }
    }

    private void advance(Minecraft client, long now) throws IOException {
        if (phase == Phase.DONE) {
            return;
        }
        if (phase.ordinal() <= Phase.REBUILD.ordinal() && now >= nextLog) {
            LOGGER.info("phase={} screen={} chunks={} builds={} steadyRetries={}", phase, client.gui.screen(), chunks, BenchmarkCounters.builds(), retries);
            nextLog = now + 5 * SECOND;
        }
        if (phase == Phase.OPEN) {
            if (client.isGameLoadFinished() && client.gui.overlay() == null && client.gui.screen() != null) {
                verifyOptions(client);
                String world = Path.of(config.save).getFileName().toString();
                if (!client.getLevelSource().levelExists(world)) {
                    throw new IllegalStateException("Missing mounted benchmark world");
                }
                phase = Phase.JOIN;
                client.createWorldOpenFlows().openWorld(world, client::stop);
            }
            return;
        }
        var server = client.getSingleplayerServer();
        var player = client.player;
        if (server == null || player == null || client.level == null || client.gui.screen() != null || client.isPaused()) {
            if (phase.ordinal() >= Phase.REBUILD.ordinal()) {
                throw new IllegalStateException("Benchmark interrupted");
            }
            return;
        }
        if (phase == Phase.JOIN) {
            if (!Files.isSameFile(server.getWorldPath(LevelResource.ROOT), Path.of(config.save))) {
                throw new IllegalStateException("Refusing to configure a different world");
            }
            phase = Phase.COMMANDS;
            server.execute(() -> {
                var source = server.createCommandSourceStack().withSuppressedOutput();
                for (String command : config.commands) {
                    server.getCommands().performPrefixedCommand(source, command);
                }
                configured = true;
            });
            return;
        }
        if (phase == Phase.COMMANDS) {
            if (!configured || !player.isSpectator() || player.position().distanceTo(points[0]) > 0.1 || client.level.isRaining() || client.level.getOverworldClockTime() != 6000) {
                return;
            }
            var rules = server.getGameRules();
            if (rules.get(GameRules.ADVANCE_WEATHER) || rules.get(GameRules.ADVANCE_TIME)) {
                throw new IllegalStateException("Time or weather advancement enabled");
            }
            client.mouseHandler.releaseMouse();
            phase = Phase.LOAD;
            lastChange = now;
        }
        if (phase == Phase.LOAD || phase == Phase.REBUILD) {
            pose(client, points[0]);
            int loaded = client.level.getChunkSource().getLoadedChunksCount();
            long builds = BenchmarkCounters.builds();
            if (chunks != loaded || builds != previousBuilds || previousUploads != BenchmarkCounters.geometryUploads || !BenchmarkCounters.idle() || !client.levelRenderer.hasRenderedAllSections()) {
                burst = null;
                previousUploads = BenchmarkCounters.geometryUploads;
                lastChange = now;
                chunks = loaded;
                previousBuilds = builds;
                return;
            }
            if (phase == Phase.LOAD) {
                if (now - lastChange >= 3 * SECOND && chunks >= 2.8 * config.distance * config.distance) {
                    verifyOptions(client);
                    if (client.options.getEffectiveRenderDistance() != config.distance || client.level.getOverworldClockTime() != 6000) {
                        throw new IllegalStateException("World preset changed");
                    }
                    LOGGER.info("Rebuilding {} chunks at {}", chunks, player.position());
                    phase = Phase.REBUILD;
                    start = BenchmarkCounters.startWindow();
                    started = System.nanoTime();
                    lastChange = started;
                    client.levelExtractor.allChanged();
                }
            } else if (burst == null && builds > start.sections()) {
                // First drained frame is provisional. Any new work invalidates it, including delayed uploads.
                burst = BenchmarkCounters.snapshot().delta(start);
                lastChange = now;
                rebuilt = now - started;
            } else if (burst != null && now - lastChange >= 2 * SECOND) {
                confirmation = (now - lastChange) / 1e6;
                LOGGER.info("Rebuilt in {} ms plus {} ms drain confirmation {}", rebuilt / 1e6, confirmation, burst);
                if (config.rebuildOnly) {
                    phase = Phase.DONE;
                    TerrainTimings.close();
                    var result = new Results(chunks, rebuilt / 1e6, confirmation, burst, null, null);
                    Files.writeString(directory.resolve("measurements.json"), new Gson().toJson(result));
                    client.stop();
                    return;
                }
                phase = Phase.STEADY;
                startWindow(steady);
            }
            return;
        }
        if (production && (!extractedFrame || !submittedFrame || (config.source.equals("sodium") ? sections != 0 || heaps != 0 || faces != 0 : sections == 0))) {
            throw new IllegalStateException("Missing extraction or submission");
        }
        if (phase == Phase.STEADY) {
            steady.add(now);
            pose(client, points[0]);
            if (!BenchmarkCounters.idle() || BenchmarkCounters.builds() != start.sections()) {
                retries++;
                startWindow(steady);
            } else if (now - started >= config.steadySeconds * SECOND) {
                interval.commit();
                stationary = BenchmarkCounters.snapshot().delta(start);
                LOGGER.info("Steady window complete after {} retries {}", retries, stationary);
                phase = Phase.FLIGHT;
                startWindow(flight);
            }
            return;
        }
        flight.add(now);
        double fraction = Math.min(1, (double) (now - started) / (config.flightSeconds * SECOND));
        double target = fraction * distances[distances.length - 1];
        int i = 1;
        while (i < points.length - 1 && target > distances[i]) {
            i++;
        }
        pose(client, points[i - 1].lerp(points[i], (target - distances[i - 1]) / (distances[i] - distances[i - 1])));
        if (fraction >= 1) {
            interval.commit();
            var streaming = BenchmarkCounters.snapshot().delta(start);
            var result = new Results(chunks, rebuilt / 1e6, confirmation, burst, stationary, streaming);
            phase = Phase.DONE;
            TerrainTimings.close();
            Files.writeString(directory.resolve("windows.csv"), "phase,startMs,endMs\n"
                + "steady," + steady.startMs + "," + flight.startMs + "\n"
                + "flight," + flight.startMs + "," + System.currentTimeMillis() + "\n");
            steady.write(directory.resolve("steady.csv"));
            flight.write(directory.resolve("flight.csv"));
            Files.writeString(directory.resolve("measurements.json"), new Gson().toJson(result));
            LOGGER.info("Benchmark complete {}", result);
            client.stop();
        }
    }

    private void verifyOptions(Minecraft client) {
        var options = client.options;
        var window = client.getWindow();
        if (window.getWidth() != config.width || window.getHeight() != config.height || options.renderDistance().get() != config.distance || options.simulationDistance().get() != config.simulation || options.enableVsync().get() || options.framerateLimit().get() != 260 || options.pauseOnLostFocus || options.inactivityFpsLimit().get() != InactivityFpsLimit.MINIMIZED || options.improvedTransparency().get() != config.improvedTransparency) {
            throw new IllegalStateException("Unexpected options or framebuffer " + window.getWidth() + "x" + window.getHeight());
        }
    }

    private void pose(Minecraft client, Vec3 position) {
        var player = client.player;
        player.setDeltaMovement(Vec3.ZERO);
        player.setPos(position);
        player.setYRot(config.yaw);
        player.setXRot(config.pitch);
        player.setOldPosAndRot();
    }

    @Name("dev.luciora.harness.Window")
    @StackTrace(false)
    static final class Window extends Event {
        String phase;
    }

    private Window interval;

    private void startWindow(Frames frames) {
        // A retry discards its partial recording along with its incomplete CSV samples.
        interval = new Window();
        interval.phase = frames == steady ? "steady" : "flight";
        interval.begin();
        start = BenchmarkCounters.startWindow();
        started = System.nanoTime();
        frames.reset(started);
    }

    /**
     * Store primitive samples only. Defer CSV formatting and disk I/O until after both windows.
     */
    private static final class Frames {
        private static final int STRIDE = 61;
        private final long[] samples = new long[STRIDE * 100_000];
        private int cursor;
        private long previous;
        private long startMs;
        private long allocated;
        private long cpu;

        void reset(long now) {
            startMs = System.currentTimeMillis();
            cursor = 0;
            previous = now;
            allocated = BenchmarkCounters.allocated();
            cpu = BenchmarkCounters.cpu();
            clearTimers();
        }

        private static void clearTimers() {
            compileNs = entitiesNs = syncNs = enqueueNs = 0;
            compileCalls = entityCalls = 0;
            gpuRigidQuads = gpuParticleQuads = 0;
            terrainMdi = terrainRecords = terrainUpload = terrainPlanNs = terrainRecordNs = depthPlanNs = depthRecordNs = depthCalls = depthRecords = 0;
            gpuBatches = gpuNs = waitNs = prepareNs = rdgNs = presentNs = 0;
            stagingCapacity = dynamicCapacity = drawCalls = bindCalls = worldGpuNs = depthGpuNs = 0;
            translucentIndices = translucentRecords = translucentMdi = 0;
            translucentIndexBytes = translucentOrderBytes = translucentUploadNs = 0;
            tapePooled = tapeFull = tapeBytesRejected = tapeRefsRejected = 0;
            solidGpuNs = cutoutGpuNs = translucentGpuNs = 0;
            solidIndices = cutoutIndices = solidRecords = cutoutRecords = 0;
        }

        void add(long now) {
            long bytes = BenchmarkCounters.allocated();
            samples[cursor++] = now - previous;
            samples[cursor++] = bytes - allocated;
            samples[cursor++] = extract;
            samples[cursor++] = submit;
            samples[cursor++] = heaps;
            samples[cursor++] = sections;
            samples[cursor++] = faces;
            samples[cursor++] = BenchmarkCounters.builds();
            long currentCpu = BenchmarkCounters.cpu();
            samples[cursor++] = currentCpu - cpu;
            cpu = currentCpu;
            samples[cursor++] = rigid;
            samples[cursor++] = particles;
            samples[cursor++] = fallback;
            samples[cursor++] = opaque;
            samples[cursor++] = compileNs;
            samples[cursor++] = compileCalls;
            samples[cursor++] = entitiesNs;
            samples[cursor++] = entityCalls;
            samples[cursor++] = syncNs;
            samples[cursor++] = enqueueNs;
            samples[cursor++] = gpuBatches;
            samples[cursor++] = gpuNs;
            samples[cursor++] = waitNs;
            samples[cursor++] = prepareNs;
            samples[cursor++] = rdgNs;
            samples[cursor++] = presentNs;
            samples[cursor++] = stagingCapacity;
            samples[cursor++] = dynamicCapacity;
            samples[cursor++] = drawCalls;
            samples[cursor++] = bindCalls;
            samples[cursor++] = worldGpuNs;
            samples[cursor++] = solidGpuNs;
            samples[cursor++] = cutoutGpuNs;
            samples[cursor++] = translucentGpuNs;
            samples[cursor++] = worldGpuNs - solidGpuNs - cutoutGpuNs - translucentGpuNs;
            samples[cursor++] = solidIndices;
            samples[cursor++] = cutoutIndices;
            samples[cursor++] = solidRecords;
            samples[cursor++] = cutoutRecords;
            samples[cursor++] = depthGpuNs;
            samples[cursor++] = terrainMdi;
            samples[cursor++] = terrainRecords;
            samples[cursor++] = terrainUpload;
            samples[cursor++] = terrainPlanNs;
            samples[cursor++] = terrainRecordNs;
            samples[cursor++] = depthPlanNs;
            samples[cursor++] = depthRecordNs;
            samples[cursor++] = depthCalls;
            samples[cursor++] = depthRecords;
            samples[cursor++] = gpuRigidQuads;
            samples[cursor++] = gpuParticleQuads;
            samples[cursor++] = drawCalls - terrainMdi;
            samples[cursor++] = tapePooled;
            samples[cursor++] = tapeFull;
            samples[cursor++] = tapeBytesRejected;
            samples[cursor++] = tapeRefsRejected;
            samples[cursor++] = translucentIndices;
            samples[cursor++] = translucentRecords;
            samples[cursor++] = translucentMdi;
            samples[cursor++] = translucentIndexBytes;
            samples[cursor++] = translucentOrderBytes;
            samples[cursor++] = translucentUploadNs;
            clearTimers();
            previous = now;
            allocated = bytes;
        }

        void write(Path path) throws IOException {
            try (var out = Files.newBufferedWriter(path)) {
                out.write("frameNs,allocatedBytes,extractNs,submitNs,heaps,sections,faces,builds,"
                    + "mainCpuNs,rigidQuads,particleQuads,fallbackQuads,opaqueDraws,compileNs,compileCalls,entitiesNs,entityCalls,"
                    + "syncNs,enqueueNs,gpuBatches,gpuNs,waitNs,prepareNs,rdgNs,presentNs,stagingCapacity,dynamicCapacity,"
                    + "drawCalls,bindCalls,worldGpuNs,solidGpuNs,cutoutGpuNs,translucentGpuNs,otherWorldGpuNs,"
                    + "solidIndices,cutoutIndices,solidRecords,cutoutRecords,depthGpuNs,"
                    + "terrainMdi,terrainRecords,terrainUpload,terrainPlanNs,terrainRecordNs,depthPlanNs,depthRecordNs,depthCalls,depthRecords,gpuRigidQuads,gpuParticleQuads,"
                    + "nonMdiDraws,tapePooled,tapeFull,tapeBytesRejected,tapeRefsRejected,translucentIndices,translucentRecords,translucentMdi,"
                    + "translucentIndexBytes,translucentOrderBytes,translucentUploadNs\n");
                for (int i = 0; i < cursor; i++) {
                    out.write(Long.toString(samples[i]));
                    out.write(i % STRIDE == STRIDE - 1 ? '\n' : ',');
                }
            }
        }
    }
}
