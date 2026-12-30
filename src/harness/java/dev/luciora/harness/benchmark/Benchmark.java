package dev.luciora.harness.benchmark;

import com.google.gson.Gson;
import dev.luciora.harness.HarnessMode;
import dev.luciora.harness.benchmark.BenchmarkCounters.Snapshot;
import it.unimi.dsi.fastutil.longs.Long2IntOpenHashMap;
import it.unimi.dsi.fastutil.longs.LongOpenHashSet;

import java.io.IOException;
import java.io.UncheckedIOException;
import java.lang.reflect.Field;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import java.util.concurrent.Future;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.Consumer;

import jdk.jfr.Event;
import jdk.jfr.Name;
import jdk.jfr.StackTrace;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.InactivityFpsLimit;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.SectionOcclusionGraph;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.CompiledSectionMesh;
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
    static Consumer<Boolean> terrainStageCapture;
    static boolean stageCapturedFrame;
    static long[] stageResident = new long[0];
    static int[] stageResidentMasks = new int[0];
    static int stageResidentCount;
    static long[] stageVisible = new long[0];
    static int[] stageVisibleMasks = new int[0];
    static int stageVisibleCount;
    static int stageInvalidVisibleIds;
    static int stageManagedMask;
    static boolean stageTracksUnmanaged;
    static int stageRenderedMask;
    static final int[] stageUnmanagedDraws = new int[3];

    public static void model(long elapsed) {
        compileNs += elapsed;
        compileCalls++;
    }

    public static void entity(long elapsed) {
        entitiesNs += elapsed;
        entityCalls++;
    }

    private static final int MAX_VERIFY_PASSES = 5;
    private static final int MAX_BASELINE_RESETS = 5;
    private static final long VERIFY_IDLE_CONFIRM_NS = 500_000_000L;
    private static final ChunkSectionLayer[] CHUNK_LAYERS = ChunkSectionLayer.values();
    private static final Field OCCLUSION_NEEDS_FULL = occlusionField("needsFullUpdate");
    private static final Field OCCLUSION_FULL_TASK = occlusionField("fullUpdateTask");
    private static final Field OCCLUSION_NEEDS_FRUSTUM = occlusionField("needsFrustumUpdate");

    private static Field occlusionField(String name) {
        try {
            var field = SectionOcclusionGraph.class.getDeclaredField(name);
            field.setAccessible(true);
            return field;
        } catch (ReflectiveOperationException error) {
            throw new IllegalStateException("Missing SectionOcclusionGraph." + name, error);
        }
    }

    private static boolean occlusionSettled(SectionOcclusionGraph graph) {
        try {
            boolean needsFull = OCCLUSION_NEEDS_FULL.getBoolean(graph);
            Future<?> task = (Future<?>) OCCLUSION_FULL_TASK.get(graph);
            AtomicBoolean needsFrustum = (AtomicBoolean) OCCLUSION_NEEDS_FRUSTUM.get(graph);
            return !needsFull && (task == null || task.isDone()) && !needsFrustum.get();
        } catch (IllegalAccessException error) {
            throw new IllegalStateException("Failed reading SectionOcclusionGraph state", error);
        }
    }

    private enum Phase {OPEN, JOIN, COMMANDS, LOAD, REBUILD, VERIFY, STEADY, FLIGHT, DONE}

    private enum VerifyState {WAIT_STABLE_BASELINE, CAPTURE_INITIAL, RECOMPUTING}

    record Config(String save, String source, String mode, int distance, int simulation, int width, int height,
                  boolean improvedTransparency, List<String> commands, double[][] route, float yaw, float pitch,
                  int steadySeconds, int flightSeconds, boolean rebuildOnly) {
    }

    private record Results(int chunks, double rebuildWallMs, double confirmationMs, Snapshot rebuild, Snapshot steady,
                           Snapshot flight, CompletenessTracker.Report completeness) {
    }

    private final Config config;
    private final Path directory;
    private final boolean production;
    private final Frames steady = new Frames();
    private final Frames flight = new Frames();
    private final CompletenessTracker completeness = new CompletenessTracker();
    private final Vec3[] points;
    private final double[] distances;
    private Phase phase = Phase.OPEN;
    private VerifyState verifyState = VerifyState.CAPTURE_INITIAL;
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
    private CompletenessTracker.Report completenessReport;
    private double confirmation;
    private int retries;
    private int verifyPass;
    private int verifyPassFrames;
    private long verifyPassBuilds;
    private long verifyLastChange;
    private int verifyBaselineResets;

    public static void initialize(Path path) {
        try {
            instance = new Benchmark(path);
        } catch (IOException error) {
            throw new UncheckedIOException(error);
        }
    }

    static Config parseConfig(String json) {
        Config parsed = new Gson().fromJson(json, Config.class);
        if (parsed == null || parsed.mode == null) {
            throw new IllegalArgumentException("Invalid benchmark config");
        }
        if (parsed.source != null && !parsed.source.equals("vanilla")) {
            throw new IllegalArgumentException(
                "Unsupported benchmark terrain source '" + parsed.source + "'; only 'vanilla' is supported");
        }
        return parsed;
    }

    static void validateEnvironment(Config config, boolean production, boolean nativeMode,
                                    String sodiumProperty, boolean sodiumModLoaded) {
        HarnessMode.requireVanillaSource(sodiumProperty, sodiumModLoaded);
        if (production != !config.mode.equals("reference") || nativeMode != config.mode.equals("luciora-native")) {
            throw new IllegalStateException("Incorrect benchmark classpath");
        }
    }

    private Benchmark(Path path) throws IOException {
        config = parseConfig(Files.readString(path));
        directory = path.toAbsolutePath().getParent();
        var loader = FabricLoader.getInstance();
        production = loader.isModLoaded("luciora");
        boolean nativeMode = System.getProperty("luciora.native.dir") != null;
        validateEnvironment(config, production, nativeMode,
            System.getProperty(HarnessMode.SODIUM_PROPERTY), loader.isModLoaded("sodium"));
        if (production) {
            new BenchmarkTelemetry(nativeMode);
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
                stageCapturedFrame = false;
            } catch (IOException error) {
                throw new UncheckedIOException(error);
            }
        }
    }

    private void advance(Minecraft client, long now) throws IOException {
        if (phase == Phase.DONE) {
            return;
        }
        if (phase.ordinal() <= Phase.VERIFY.ordinal() && now >= nextLog) {
            LOGGER.info("phase={} screen={} chunks={} builds={} verifyPass={} steadyRetries={}", phase, client.gui.screen(), chunks, BenchmarkCounters.builds(), verifyPass, retries);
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
                    BenchmarkCounters.startSectionTracking();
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
                phase = Phase.VERIFY;
                verifyState = VerifyState.CAPTURE_INITIAL;
                verifyPass = 0;
                verifyBaselineResets = 0;
                setTerrainStageCapture(true);
            }
            return;
        }
        if (phase == Phase.VERIFY) {
            advanceVerify(client, now);
            return;
        }
        if (production && (!extractedFrame || !submittedFrame || sections == 0)) {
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
            var result = new Results(chunks, rebuilt / 1e6, confirmation, burst, stationary, streaming, completenessReport);
            phase = Phase.DONE;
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

    private void setTerrainStageCapture(boolean enabled) {
        if (terrainStageCapture != null) {
            terrainStageCapture.accept(enabled);
        }
    }

    private void finishRebuildOrStartSteady(Minecraft client) throws IOException {
        if (config.rebuildOnly) {
            phase = Phase.DONE;
            var result = new Results(chunks, rebuilt / 1e6, confirmation, burst, null, null, completenessReport);
            Files.writeString(directory.resolve("measurements.json"), new Gson().toJson(result));
            client.stop();
            return;
        }
        phase = Phase.STEADY;
        startWindow(steady);
    }

    private void advanceVerify(Minecraft client, long now) throws IOException {
        pose(client, points[0]);
        int loaded = client.level.getChunkSource().getLoadedChunksCount();
        long builds = BenchmarkCounters.builds();
        if (verifyState == VerifyState.WAIT_STABLE_BASELINE) {
            boolean ready = loaded == chunks
                && occlusionSettled(client.levelRenderer.sectionOcclusionGraph())
                && builds == previousBuilds
                && previousUploads == BenchmarkCounters.geometryUploads
                && BenchmarkCounters.idle()
                && client.levelRenderer.hasRenderedAllSections()
                && (!production || stageCapturedFrame);
            if (!ready) {
                chunks = loaded;
                previousBuilds = builds;
                previousUploads = BenchmarkCounters.geometryUploads;
                verifyLastChange = now;
                return;
            }
            if (now - verifyLastChange < 2 * SECOND) {
                return;
            }
            verifyState = VerifyState.CAPTURE_INITIAL;
        }
        if (verifyState == VerifyState.CAPTURE_INITIAL) {
            if (loaded != chunks) {
                resetVerifyBaseline(loaded, builds, now);
                return;
            }
            if (production && !stageCapturedFrame) {
                return;
            }
            completeness.begin(captureStages(client), builds, now);
            verifyPass = 1;
            verifyPassFrames = 0;
            verifyPassBuilds = builds;
            verifyLastChange = now;
            previousBuilds = builds;
            previousUploads = BenchmarkCounters.geometryUploads;
            verifyState = VerifyState.RECOMPUTING;
            client.levelRenderer.sectionOcclusionGraph().invalidate();
            return;
        }
        verifyPassFrames++;
        if (loaded != chunks) {
            resetVerifyBaseline(loaded, builds, now);
            return;
        }
        boolean occlusionReady = verifyPassFrames >= 2 && occlusionSettled(client.levelRenderer.sectionOcclusionGraph());
        if (!occlusionReady || builds != previousBuilds || previousUploads != BenchmarkCounters.geometryUploads
            || !BenchmarkCounters.idle() || !client.levelRenderer.hasRenderedAllSections()
            || (production && !stageCapturedFrame)) {
            previousBuilds = builds;
            previousUploads = BenchmarkCounters.geometryUploads;
            verifyLastChange = now;
            return;
        }
        long requiredConfirm = builds > verifyPassBuilds ? 2 * SECOND : VERIFY_IDLE_CONFIRM_NS;
        if (now - verifyLastChange < requiredConfirm) {
            return;
        }
        boolean converged = completeness.recordPass(captureStages(client), builds);
        if (!converged && verifyPass < MAX_VERIFY_PASSES) {
            verifyPass++;
            verifyPassFrames = 0;
            verifyPassBuilds = builds;
            verifyLastChange = now;
            previousBuilds = builds;
            previousUploads = BenchmarkCounters.geometryUploads;
            client.levelRenderer.sectionOcclusionGraph().invalidate();
            return;
        }
        completenessReport = completeness.finish(now, builds, converged, verifyBaselineResets);
        setTerrainStageCapture(false);
        BenchmarkCounters.stopSectionTracking();
        LOGGER.info("Scene completeness {}", completenessReport);
        if (!completenessReport.converged()) {
            throw new IllegalStateException("Scene failed to converge within " + MAX_VERIFY_PASSES + " fixed-camera passes: " + completenessReport);
        }
        boolean strict = Boolean.getBoolean("luciora.harness.strictCompleteness");
        if (!completenessReport.passesGate(production, strict)) {
            throw new IllegalStateException("Scene completeness violation: " + completenessReport);
        }
        finishRebuildOrStartSteady(client);
    }

    private void resetVerifyBaseline(int loaded, long builds, long now) {
        if (++verifyBaselineResets > MAX_BASELINE_RESETS) {
            throw new IllegalStateException("Loaded chunk count failed to stabilize during completeness verify (resets="
                + verifyBaselineResets + ", chunks=" + loaded + ")");
        }
        LOGGER.info("Loaded chunks changed during completeness verify ({} -> {}); re-establishing stable baseline ({}/{})",
            chunks, loaded, verifyBaselineResets, MAX_BASELINE_RESETS);
        chunks = loaded;
        verifyPass = 0;
        verifyPassFrames = 0;
        previousBuilds = builds;
        previousUploads = BenchmarkCounters.geometryUploads;
        verifyLastChange = now;
        verifyState = VerifyState.WAIT_STABLE_BASELINE;
    }

    private CompletenessTracker.StageSnapshot captureStages(Minecraft client) {
        var visibleSections = client.levelRenderer.visibleSections();
        LongOpenHashSet candidates = new LongOpenHashSet(visibleSections.size());
        LongOpenHashSet candidatesCompiled = new LongOpenHashSet(visibleSections.size());
        Long2IntOpenHashMap published = new Long2IntOpenHashMap(visibleSections.size());
        for (int i = 0; i < visibleSections.size(); i++) {
            var section = visibleSections.get(i);
            long node = section.getSectionNode();
            candidates.add(node);
            var mesh = section.getSectionMesh();
            if (mesh != CompiledSectionMesh.UNCOMPILED) {
                candidatesCompiled.add(node);
                if (mesh instanceof CompiledSectionMesh compiled && compiled.hasRenderableLayers()) {
                    int mask = 0;
                    for (var layer : CHUNK_LAYERS) {
                        if (compiled.getSectionDraw(layer) != null) {
                            mask |= 1 << layer.ordinal();
                        }
                    }
                    if (mask != 0) {
                        published.put(node, mask);
                    }
                }
            }
        }
        LongOpenHashSet scheduled = BenchmarkCounters.snapshotScheduled();
        LongOpenHashSet completed = BenchmarkCounters.snapshotCompleted();
        Long2IntOpenHashMap resident;
        Long2IntOpenHashMap visible;
        Long2IntOpenHashMap drawn;
        int invalidVisibleIds;
        if (production) {
            resident = new Long2IntOpenHashMap(stageResidentCount);
            for (int i = 0; i < stageResidentCount; i++) {
                resident.put(stageResident[i], stageResidentMasks[i]);
            }
            visible = new Long2IntOpenHashMap(stageVisibleCount);
            for (int i = 0; i < stageVisibleCount; i++) {
                visible.put(stageVisible[i], stageVisibleMasks[i]);
            }
            drawn = CompletenessTracker.computeDrawn(stageVisible, stageVisibleMasks, stageVisibleCount,
                stageManagedMask, stageRenderedMask, stageTracksUnmanaged ? stageUnmanagedDraws : null);
            invalidVisibleIds = stageInvalidVisibleIds;
        } else {
            resident = new Long2IntOpenHashMap(published);
            visible = new Long2IntOpenHashMap(published);
            drawn = new Long2IntOpenHashMap(published);
            invalidVisibleIds = 0;
        }
        return new CompletenessTracker.StageSnapshot(candidates, candidatesCompiled, scheduled, completed,
            published, resident, visible, drawn, invalidVisibleIds);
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
