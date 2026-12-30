package dev.luciora.harness;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.GpuFence;
import dev.luciora.diagnostics.ExtractionProfile;
import dev.luciora.diagnostics.SceneTelemetry;
import it.unimi.dsi.fastutil.longs.LongOpenHashSet;

import java.lang.reflect.Field;
import java.util.List;
import java.util.concurrent.Future;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicReference;

import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.SectionOcclusionGraph;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.CompiledSectionMesh;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSection;
import net.minecraft.client.renderer.state.level.LevelRenderState;
import net.minecraft.core.BlockPos;
import net.minecraft.core.SectionPos;
import net.minecraft.world.level.GameType;
import net.minecraft.world.level.LevelSettings;
import net.minecraft.world.level.WorldDataConfiguration;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.levelgen.WorldOptions;
import net.minecraft.world.level.levelgen.presets.WorldPresets;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

/**
 * Deterministic live-world regression suite covering occlusion propagation (P1-01/P1-02),
 * compile/upload publication races (P1-03), live MDI switching on both Vanilla & Titan (P1-04),
 * and isolated 360-degree behind-camera SOLID + CUTOUT resident depth rendering (P2-04).
 * Runs exclusively in LucioraSceneProbe.
 */
public final class TerrainRegressionProbe {
    private static final Logger LOGGER = LoggerFactory.getLogger("TerrainRegressionProbe");
    private static final String WORLD = "LucioraSceneProbe";
    private static final long P1_01_FORK = SectionPos.asLong(1, 13, 1);
    private static final long P1_01_TARGET = SectionPos.asLong(1, 13, 2);
    private static final long P1_02_INTERMEDIATE = SectionPos.asLong(3, 13, 0);
    private static final long P1_02_GATE = SectionPos.asLong(4, 13, 1);
    private static final long P1_02_TARGET = SectionPos.asLong(4, 13, 2);
    private static final long P1_03_LOCAL = SectionPos.asLong(0, 13, 5);
    private static final long P2_04_BEHIND = SectionPos.asLong(0, 17, 10);

    private static final Field OCCLUSION_NEEDS_FULL = occlusionField("needsFullUpdate");
    private static final Field OCCLUSION_FULL_TASK = occlusionField("fullUpdateTask");
    private static final Field OCCLUSION_NEEDS_FRUSTUM = occlusionField("needsFrustumUpdate");
    private static final Field OCCLUSION_CURRENT_GRAPH = occlusionField("currentGraph");

    private static volatile Boolean mdiOverride;
    private static volatile int separateDrawsObserved;
    private static volatile int orderedTranslucentObserved;
    private static volatile boolean checkFirstNonMdiFrame;
    private static volatile boolean checkFirstRecoverFrame;
    private static volatile int[] p104BaselineRgb;
    private static volatile int p104FirstNonMdiDiff = -1;
    private static volatile int p104FirstRecoverDiff = -1;

    private enum Stage {
        INIT,
        P1_01_SETUP, P1_01_WAIT_CLOSED, P1_01_WAIT_OPEN, P1_01_VERIFY_INVALIDATE,
        P1_02_SETUP, P1_02_WAIT_CLOSED, P1_02_WAIT_OPEN,
        P1_03_SETUP, P1_03_WAIT_READY,
        P1_03_EMPTY_RACE_ARM, P1_03_EMPTY_RACE_WAIT_PAUSE, P1_03_EMPTY_RACE_PUBLISH_SOLID, P1_03_EMPTY_RACE_VERIFY,
        P1_03_UPLOAD_RACE_PREP, P1_03_UPLOAD_RACE_WAIT_PAUSE, P1_03_UPLOAD_RACE_PUBLISH_EMPTY, P1_03_UPLOAD_RACE_VERIFY,
        P1_03_ABA_ARM, P1_03_ABA_WAIT_PAUSE, P1_03_ABA_CHECK_FAR, P1_03_ABA_CHECK_RETURN, P1_03_ABA_VERIFY,
        P1_03_VIEWAREA_PREP, P1_03_VIEWAREA_WAIT_PAUSE, P1_03_VIEWAREA_REBUILD, P1_03_VIEWAREA_VERIFY,
        P1_04_SETUP, P1_04_BASELINE, P1_04_NON_MDI, P1_04_RECOVER,
        P2_04_SETUP, P2_04_WARM_BOTH, P2_04_SKY_BOTH,
        P2_04_REMOVE_SOLID, P2_04_WARM_CUTOUT_ONLY, P2_04_SKY_CUTOUT_ONLY,
        CLEANUP, DONE
    }

    private final boolean production;

    TerrainRegressionProbe() {
        var loader = FabricLoader.getInstance();
        HarnessMode.requireVanillaSource(System.getProperty(HarnessMode.SODIUM_PROPERTY), loader.isModLoaded("sodium"));
        production = loader.isModLoaded("luciora");
    }
    private Stage stage = Stage.INIT;
    private boolean opened;
    private volatile boolean pending;
    private int ticks;
    private int stageTicks;
    private int stable;
    private boolean rebuiltClosed;
    private double lockX;
    private double lockY;
    private double lockZ;
    private float lockYaw;
    private float lockPitch;
    private boolean lockPose;
    private Object savedFullTask;
    private Object savedGraphState;
    private LongOpenHashSet snapshotPublished;
    private RenderSection capturedSlot;
    private int farSx;
    private long farNode;
    private long depthCallsStart;
    private long depthRecordsStart;
    private long solidDepthPassesStart;
    private long cutoutDepthPassesStart;
    private long bothSolidDepthPasses;
    private long bothCutoutDepthPasses;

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

    private static Object occlusionFullTask(SectionOcclusionGraph graph) {
        try {
            return OCCLUSION_FULL_TASK.get(graph);
        } catch (IllegalAccessException error) {
            throw new IllegalStateException("Failed reading SectionOcclusionGraph.fullUpdateTask", error);
        }
    }

    private static Object occlusionCurrentGraph(SectionOcclusionGraph graph) {
        try {
            return ((AtomicReference<?>) OCCLUSION_CURRENT_GRAPH.get(graph)).get();
        } catch (IllegalAccessException error) {
            throw new IllegalStateException("Failed reading SectionOcclusionGraph.currentGraph", error);
        }
    }

    public static void beforeRenderLevel(LevelRenderState state) {
        Boolean override = mdiOverride;
        if (override != null) {
            state.shouldUseMultiDrawIndirectForTerrain = override;
        }
    }

    static void afterRenderLevel() {
        Boolean override = mdiOverride;
        if (override == null) {
            return;
        }
        if (!override) {
            if (DrawAudit.separateTerrainDraws > 0) {
                separateDrawsObserved++;
            }
            if (DrawAudit.translucentRecords != 0) {
                throw new IllegalStateException("Unexpected MDI translucent record on non-MDI frame: " + DrawAudit.translucentRecords);
            }
            if (checkFirstNonMdiFrame) {
                checkFirstNonMdiFrame = false;
                if (DrawAudit.separateTerrainDraws == 0) {
                    throw new IllegalStateException("P1-04 first non-MDI frame did not execute DrawSeparate");
                }
                int[] rgb = readCenterPixel(Minecraft.getInstance());
                p104FirstNonMdiDiff = maxChannelDiff(p104BaselineRgb, rgb);
                if (p104FirstNonMdiDiff > 12) {
                    throw new IllegalStateException("P1-04 REGRESSION: first non-MDI frame diverged (diff="
                        + p104FirstNonMdiDiff + " baseline=" + rgbText(p104BaselineRgb) + " first=" + rgbText(rgb) + ")");
                }
            }
        } else {
            if (DrawAudit.translucentRecords == 1) {
                orderedTranslucentObserved++;
            }
            if (checkFirstRecoverFrame) {
                checkFirstRecoverFrame = false;
                int[] rgb = readCenterPixel(Minecraft.getInstance());
                p104FirstRecoverDiff = maxChannelDiff(p104BaselineRgb, rgb);
                if (p104FirstRecoverDiff > 12) {
                    throw new IllegalStateException("P1-04 REGRESSION: first recovered MDI frame diverged (diff="
                        + p104FirstRecoverDiff + " baseline=" + rgbText(p104BaselineRgb) + " first=" + rgbText(rgb) + ")");
                }
            }
        }
    }

    void tick(Minecraft client) {
        HarnessMode.requireVanillaSource();
        if (!Boolean.getBoolean("luciora.verify")) {
            throw new IllegalStateException("Terrain regression probe requires -Dluciora.verify=true");
        }
        if (++ticks > 6000) {
            CompileRaceBarrier.clear();
            throw new IllegalStateException("Terrain regression probe timeout at stage " + stage + " (stageTicks=" + stageTicks + ")");
        }
        if (!opened) {
            if (!client.isGameLoadFinished() || client.gui.overlay() != null || client.gui.screen() == null) {
                return;
            }
            opened = true;
            client.options.pauseOnLostFocus = false;
            client.options.renderDistance().set(12);
            client.options.improvedTransparency().set(false);
            client.options.ambientOcclusion().set(true);
            if (client.getLevelSource().levelExists(WORLD)) {
                client.createWorldOpenFlows().openWorld(WORLD, client::stop);
            } else {
                var settings = new LevelSettings(WORLD, GameType.CREATIVE, LevelSettings.DifficultySettings.DEFAULT, true, WorldDataConfiguration.DEFAULT);
                client.createWorldOpenFlows().createFreshLevel(WORLD, settings, new WorldOptions(86420L, false, false), WorldPresets::createNormalWorldDimensions, client.gui.screen());
            }
            return;
        }
        var server = client.getSingleplayerServer();
        if (server == null || client.player == null || client.level == null || client.gui.screen() != null || pending) {
            return;
        }
        if (!WORLD.equals(server.getWorldData().getLevelName())) {
            throw new IllegalStateException("Refusing terrain regression probe outside fixture world");
        }
        if (client.mouseHandler.isMouseGrabbed()) {
            client.mouseHandler.releaseMouse();
        }
        if (lockPose) {
            client.player.setDeltaMovement(0, 0, 0);
            client.player.setPos(lockX, lockY, lockZ);
            client.player.setYRot(lockYaw);
            client.player.setXRot(lockPitch);
            client.player.setOldPosAndRot();
        }
        stageTicks++;
        switch (stage) {
            case INIT -> {
                execute(client, 0, 4, 0, 2, List.of(
                    "weather clear",
                    "time set noon",
                    "gamemode spectator @a",
                    "fill 0 208 0 39 223 47 minecraft:air",
                    "fill 40 208 0 79 223 47 minecraft:air"));
                transition(Stage.P1_01_SETUP);
            }
            case P1_01_SETUP -> {
                // Double-entrance U-shaped sealed stone enclosure at sy=13 (y=208..223):
                // fork (1,13,1) is initially entered only from WEST where its internal x=20 baffle blocks SOUTH;
                // opening the shrunk door (y=212..218, z=5..10) never touches z=15 so fork is NOT remeshed.
                setLock(8.5, 214.0, 8.5, -30.0F, 0.0F);
                execute(client, -1, 3, -1, 3, List.of(
                    "fill 0 208 0 31 208 47 minecraft:stone",
                    "fill 0 223 0 31 223 47 minecraft:stone",
                    "fill 0 209 0 0 222 47 minecraft:stone",
                    "fill 31 209 0 31 222 47 minecraft:stone",
                    "fill 0 209 0 31 222 0 minecraft:stone",
                    "fill 0 209 47 31 222 47 minecraft:stone",
                    "fill 1 209 31 15 222 31 minecraft:stone",
                    "fill 16 209 32 16 222 46 minecraft:stone",
                    "fill 20 209 16 20 222 31 minecraft:stone",
                    "fill 16 209 16 20 222 16 minecraft:stone",
                    "fill 16 209 31 20 222 31 minecraft:stone",
                    "setblock 24 214 38 minecraft:gold_block",
                    "fill 16 209 1 16 222 15 minecraft:stone",
                    "tp @a 8.5 214.0 8.5 -30 0"));
                rebuiltClosed = false;
                transition(Stage.P1_01_WAIT_CLOSED);
            }
            case P1_01_WAIT_CLOSED -> {
                boolean synced = nearLock(client)
                    && chunksLoaded(client, -1, 2, -1, 3)
                    && client.level.getBlockState(new BlockPos(0, 208, 0)).is(Blocks.STONE)
                    && client.level.getBlockState(new BlockPos(8, 214, 8)).isAir()
                    && client.level.getBlockState(new BlockPos(16, 214, 8)).is(Blocks.STONE)
                    && client.level.getBlockState(new BlockPos(8, 214, 24)).isAir()
                    && client.level.getBlockState(new BlockPos(18, 214, 24)).isAir()
                    && client.level.getBlockState(new BlockPos(20, 214, 24)).is(Blocks.STONE)
                    && client.level.getBlockState(new BlockPos(16, 214, 16)).is(Blocks.STONE)
                    && client.level.getBlockState(new BlockPos(24, 214, 38)).is(Blocks.GOLD_BLOCK);
                if (!synced || !settled(client)) {
                    stable = 0;
                    return;
                }
                if (!rebuiltClosed) {
                    if (++stable < 4) {
                        return;
                    }
                    rebuiltClosed = true;
                    stable = 0;
                    stageTicks = 0;
                    client.levelExtractor.allChanged();
                    return;
                }
                if (!isVisible(client, P1_01_FORK) || !hasCompiledMesh(client, P1_01_FORK)) {
                    stable = 0;
                    if (stageTicks > 200) {
                        throw new IllegalStateException("P1-01 setup failed: fork section (1,13,1) is not visible");
                    }
                    return;
                }
                if (++stable < 6) {
                    return;
                }
                if (isVisible(client, P1_01_TARGET)) {
                    throw new IllegalStateException("P1-01 setup failed: target section (1,13,2) leaked before door opened");
                }
                var graph = client.levelRenderer.sectionOcclusionGraph();
                savedFullTask = occlusionFullTask(graph);
                savedGraphState = occlusionCurrentGraph(graph);
                // Open interior door away from z=15 so fork (1,13,1) is never marked dirty; only partial update runs.
                execute(client, 0, 2, 0, 2, List.of("fill 16 212 5 16 218 10 minecraft:air"));
                transition(Stage.P1_01_WAIT_OPEN);
            }
            case P1_01_WAIT_OPEN -> {
                if (!client.level.getBlockState(new BlockPos(16, 214, 8)).isAir() || !settled(client)) {
                    stable = 0;
                    return;
                }
                if (isVisible(client, P1_01_TARGET) && layerQuads(client, P1_01_TARGET, ChunkSectionLayer.SOLID) > 0) {
                    if (++stable < 6) {
                        return;
                    }
                    var graph = client.levelRenderer.sectionOcclusionGraph();
                    if (occlusionFullTask(graph) != savedFullTask || occlusionCurrentGraph(graph) != savedGraphState) {
                        throw new IllegalStateException("P1-01 setup invalid: full occlusion rebuild ran during door open");
                    }
                    snapshotPublished = captureRenderableSections(client);
                    graph.invalidate();
                    transition(Stage.P1_01_VERIFY_INVALIDATE);
                    return;
                }
                if (stageTicks > 100) {
                    throw new IllegalStateException("P1-01 REGRESSION: target (1,13,2) stayed invisible after partial update (visible="
                        + isVisible(client, P1_01_TARGET) + ", quads=" + layerQuads(client, P1_01_TARGET, ChunkSectionLayer.SOLID) + ")");
                }
            }
            case P1_01_VERIFY_INVALIDATE -> {
                if (stageTicks < 4 || !settled(client)) {
                    return;
                }
                var after = captureRenderableSections(client);
                int added = countAdded(snapshotPublished, after);
                if (added != 0) {
                    throw new IllegalStateException("P1-01 REGRESSION: fixed-camera invalidate() discovered " + added + " new renderable sections");
                }
                LOGGER.info("Regression P1-01 verified (target (1,13,2) quads={}, invalidateAdded=0, fullTaskPreserved=true)",
                    layerQuads(client, P1_01_TARGET, ChunkSectionLayer.SOLID));
                transition(Stage.P1_02_SETUP);
            }
            case P1_02_SETUP -> {
                // Distant (>60 blocks) ray dependency enclosure at sy=13 (sx=0..4, sz=0..2):
                // baffles at z=15 and x=60 seal all alternate propagation paths so ONLY the reverse-dependency wake
                // from intermediate (3,13,0) can wake gate (4,13,1) to discover target (4,13,2).
                setLock(8.5, 214.0, 8.5, -65.0F, 0.0F);
                execute(client, -1, 5, -1, 3, List.of(
                    "fill 0 208 0 39 223 47 minecraft:air",
                    "fill 40 208 0 79 223 47 minecraft:air",
                    "fill 0 208 0 79 208 47 minecraft:stone",
                    "fill 0 223 0 79 223 47 minecraft:stone",
                    "fill 0 209 0 0 222 47 minecraft:stone",
                    "fill 79 209 0 79 222 47 minecraft:stone",
                    "fill 0 209 0 79 222 0 minecraft:stone",
                    "fill 0 209 47 79 222 47 minecraft:stone",
                    "fill 16 209 15 78 222 15 minecraft:stone",
                    "fill 16 209 16 78 222 16 minecraft:stone",
                    "fill 60 209 1 60 222 15 minecraft:stone",
                    "fill 1 209 32 63 222 32 minecraft:stone",
                    "fill 63 209 32 63 222 46 minecraft:stone",
                    "setblock 72 214 38 minecraft:emerald_block",
                    "fill 16 209 1 16 222 15 minecraft:stone",
                    "tp @a 8.5 214.0 8.5 -65 0"));
                rebuiltClosed = false;
                transition(Stage.P1_02_WAIT_CLOSED);
            }
            case P1_02_WAIT_CLOSED -> {
                boolean synced = nearLock(client)
                    && chunksLoaded(client, -1, 5, -1, 3)
                    && client.level.getBlockState(new BlockPos(0, 208, 0)).is(Blocks.STONE)
                    && client.level.getBlockState(new BlockPos(16, 214, 8)).is(Blocks.STONE)
                    && client.level.getBlockState(new BlockPos(60, 214, 8)).is(Blocks.STONE)
                    && client.level.getBlockState(new BlockPos(40, 214, 15)).is(Blocks.STONE)
                    && client.level.getBlockState(new BlockPos(8, 214, 24)).isAir()
                    && client.level.getBlockState(new BlockPos(70, 214, 24)).isAir()
                    && client.level.getBlockState(new BlockPos(72, 214, 38)).is(Blocks.EMERALD_BLOCK);
                if (!synced || !settled(client)) {
                    stable = 0;
                    return;
                }
                if (!rebuiltClosed) {
                    if (++stable < 4) {
                        return;
                    }
                    rebuiltClosed = true;
                    stable = 0;
                    stageTicks = 0;
                    client.levelExtractor.allChanged();
                    return;
                }
                if (!isVisible(client, P1_02_GATE) || !hasCompiledMesh(client, P1_02_GATE)) {
                    stable = 0;
                    if (stageTicks > 200) {
                        throw new IllegalStateException("P1-02 setup failed: gate (4,13,1) is not visible");
                    }
                    return;
                }
                if (++stable < 6) {
                    return;
                }
                if (isVisible(client, P1_02_INTERMEDIATE) || isVisible(client, P1_02_TARGET)) {
                    throw new IllegalStateException("P1-02 setup failed: intermediate/target leaked before door opened (inter="
                        + isVisible(client, P1_02_INTERMEDIATE) + ", target=" + isVisible(client, P1_02_TARGET) + ")");
                }
                var graph = client.levelRenderer.sectionOcclusionGraph();
                savedFullTask = occlusionFullTask(graph);
                savedGraphState = occlusionCurrentGraph(graph);
                execute(client, 0, 4, 0, 2, List.of("fill 16 212 5 16 218 10 minecraft:air"));
                transition(Stage.P1_02_WAIT_OPEN);
            }
            case P1_02_WAIT_OPEN -> {
                if (!client.level.getBlockState(new BlockPos(16, 214, 8)).isAir() || !settled(client)) {
                    stable = 0;
                    return;
                }
                if (isVisible(client, P1_02_INTERMEDIATE) && isVisible(client, P1_02_TARGET)
                    && layerQuads(client, P1_02_TARGET, ChunkSectionLayer.SOLID) > 0) {
                    if (++stable < 6) {
                        return;
                    }
                    var graph = client.levelRenderer.sectionOcclusionGraph();
                    if (occlusionFullTask(graph) != savedFullTask || occlusionCurrentGraph(graph) != savedGraphState) {
                        throw new IllegalStateException("P1-02 setup invalid: full occlusion rebuild ran during door open");
                    }
                    LOGGER.info("Regression P1-02 verified (distant target (4,13,2) quads={} woken by (3,13,0), fullTaskPreserved=true)",
                        layerQuads(client, P1_02_TARGET, ChunkSectionLayer.SOLID));
                    transition(Stage.P1_03_SETUP);
                    return;
                }
                if (stageTicks > 120) {
                    throw new IllegalStateException("P1-02 REGRESSION: distant target (4,13,2) stayed invisible after intermediate (3,13,0) entered graph (inter="
                        + isVisible(client, P1_02_INTERMEDIATE) + ", target=" + isVisible(client, P1_02_TARGET)
                        + ", quads=" + layerQuads(client, P1_02_TARGET, ChunkSectionLayer.SOLID) + ")");
                }
            }
            case P1_03_SETUP -> {
                // Keep camera 39.5 blocks away from (0,13,5) (distSqr=1564 >= 768) so compiles ALWAYS execute async on workers.
                int gridXZ = client.options.getEffectiveRenderDistance() * 2 + 1;
                farSx = 3 * gridXZ;
                farNode = SectionPos.asLong(farSx, 13, 5);
                setLock(8.5, 214.0, 48.5, 0.0F, 0.0F);
                execute(client, 0, 4, 0, 6, List.of(
                    "fill 0 208 0 39 223 47 minecraft:air",
                    "fill 40 208 0 79 223 47 minecraft:air",
                    "fill 0 208 80 15 223 95 minecraft:air",
                    "setblock 8 214 84 minecraft:gold_block",
                    "tp @a 8.5 214.0 48.5 0 0"));
                transition(Stage.P1_03_WAIT_READY);
            }
            case P1_03_WAIT_READY -> {
                if (!nearLock(client) || !client.level.getBlockState(new BlockPos(8, 214, 84)).is(Blocks.GOLD_BLOCK)
                    || !settled(client) || !hasSectionSolidQuads(client, P1_03_LOCAL, 6)) {
                    stable = 0;
                    return;
                }
                if (++stable < 6) {
                    return;
                }
                capturedSlot = sectionAt(client, P1_03_LOCAL);
                if (capturedSlot == null || capturedSlot.getSectionNode() != P1_03_LOCAL) {
                    throw new IllegalStateException("P1-03 setup failed: could not capture RenderSection slot for (0,13,5)");
                }
                transition(Stage.P1_03_EMPTY_RACE_ARM);
            }
            case P1_03_EMPTY_RACE_ARM -> {
                // Race 3A: pause an async EMPTY compile right before setSectionMesh, let a newer SOLID compile publish,
                // then release the stale EMPTY task. Directly proves CompileTaskMixin.luciora$publishEmptyChecked!
                CompileRaceBarrier.arm(CompileRaceBarrier.Point.BEFORE_EMPTY_PUBLISH, capturedSlot);
                execute(client, 0, 0, 5, 5, List.of("setblock 8 214 84 minecraft:air"));
                transition(Stage.P1_03_EMPTY_RACE_WAIT_PAUSE);
            }
            case P1_03_EMPTY_RACE_WAIT_PAUSE -> {
                if (!CompileRaceBarrier.arrived()) {
                    if (stageTicks > 100) {
                        CompileRaceBarrier.clear();
                        throw new IllegalStateException("P1-03 setup failed: async EMPTY task did not reach BEFORE_EMPTY_PUBLISH barrier");
                    }
                    return;
                }
                // Place 2 stacked gold blocks (10 quads, distinct from initial 6-quad block) so readiness proves Worker 2 published.
                execute(client, 0, 0, 5, 5, List.of("fill 8 214 84 8 215 84 minecraft:gold_block"));
                transition(Stage.P1_03_EMPTY_RACE_PUBLISH_SOLID);
            }
            case P1_03_EMPTY_RACE_PUBLISH_SOLID -> {
                if (!client.level.getBlockState(new BlockPos(8, 215, 84)).is(Blocks.GOLD_BLOCK)
                    || !hasSectionSolidQuads(client, P1_03_LOCAL, 10)) {
                    if (stageTicks > 120) {
                        CompileRaceBarrier.clear();
                        throw new IllegalStateException("P1-03 setup failed: newer 10-quad SOLID task did not publish while EMPTY task paused");
                    }
                    return;
                }
                CompileRaceBarrier.releaseAndAwait();
                transition(Stage.P1_03_EMPTY_RACE_VERIFY);
            }
            case P1_03_EMPTY_RACE_VERIFY -> {
                if (!settled(client)) {
                    stable = 0;
                    return;
                }
                if (++stable < 6) {
                    return;
                }
                assertSectionSolidQuads(client, P1_03_LOCAL, 10, "P1-03 REGRESSION: late EMPTY publish overwrote newer gold blocks");
                checkNoErrors();
                transition(Stage.P1_03_UPLOAD_RACE_PREP);
            }
            case P1_03_UPLOAD_RACE_PREP -> {
                if (!client.level.getBlockState(new BlockPos(8, 215, 84)).is(Blocks.GOLD_BLOCK) || !settled(client)
                    || !hasSectionSolidQuads(client, P1_03_LOCAL, 10)) {
                    stable = 0;
                    return;
                }
                // Race 3B: starting from a non-empty 10-quad mesh, pause a 54-quad SOLID task right before addSectionBuffersToUberBuffer,
                // publish EMPTY (proving Worker 2 replaced the 10-quad mesh), then release the stale 54-quad SOLID upload.
                CompileRaceBarrier.arm(CompileRaceBarrier.Point.BEFORE_UPLOAD, capturedSlot);
                execute(client, 0, 0, 5, 5, List.of("fill 7 213 83 9 215 85 minecraft:stone"));
                transition(Stage.P1_03_UPLOAD_RACE_WAIT_PAUSE);
            }
            case P1_03_UPLOAD_RACE_WAIT_PAUSE -> {
                if (!CompileRaceBarrier.arrived()) {
                    if (stageTicks > 100) {
                        CompileRaceBarrier.clear();
                        throw new IllegalStateException("P1-03 setup failed: async SOLID task did not reach BEFORE_UPLOAD barrier");
                    }
                    return;
                }
                execute(client, 0, 0, 5, 5, List.of("fill 7 213 83 9 215 85 minecraft:air"));
                transition(Stage.P1_03_UPLOAD_RACE_PUBLISH_EMPTY);
            }
            case P1_03_UPLOAD_RACE_PUBLISH_EMPTY -> {
                if (!client.level.getBlockState(new BlockPos(8, 214, 84)).isAir()
                    || !isSectionEmpty(client, P1_03_LOCAL)) {
                    if (stageTicks > 120) {
                        CompileRaceBarrier.clear();
                        throw new IllegalStateException("P1-03 setup failed: newer EMPTY task did not publish while SOLID task paused");
                    }
                    return;
                }
                CompileRaceBarrier.releaseAndAwait();
                transition(Stage.P1_03_UPLOAD_RACE_VERIFY);
            }
            case P1_03_UPLOAD_RACE_VERIFY -> {
                if (!settled(client)) {
                    stable = 0;
                    return;
                }
                if (++stable < 6) {
                    return;
                }
                assertSectionEmpty(client, P1_03_LOCAL, "P1-03 REGRESSION: late SOLID upload overwrote newer EMPTY mesh");
                checkNoErrors();
                transition(Stage.P1_03_ABA_ARM);
            }
            case P1_03_ABA_ARM -> {
                // Race 3C: true same-slot A -> B -> A reuse where ViewArea wraps capturedSlot onto farNode (farSx = 3 * gridXZ)
                // and back onto A while Task 1 (3x3x3 stone = 54 quads) waits at BEFORE_UPLOAD.
                CompileRaceBarrier.arm(CompileRaceBarrier.Point.BEFORE_UPLOAD, capturedSlot);
                execute(client, 0, 0, 5, 5, List.of("fill 7 213 83 9 215 85 minecraft:stone"));
                transition(Stage.P1_03_ABA_WAIT_PAUSE);
            }
            case P1_03_ABA_WAIT_PAUSE -> {
                if (!CompileRaceBarrier.arrived()) {
                    if (stageTicks > 100) {
                        CompileRaceBarrier.clear();
                        throw new IllegalStateException("P1-03 setup failed: ABA stone task did not reach BEFORE_UPLOAD barrier");
                    }
                    return;
                }
                int farX0 = farSx * 16;
                setLock(farX0 + 8.5, 214.0, 48.5, 0.0F, 0.0F);
                execute(client, farSx - 1, farSx + 1, 3, 6, List.of(
                    "fill " + farX0 + " 208 80 " + (farX0 + 15) + " 223 95 minecraft:air",
                    "tp @a " + (farX0 + 8.5) + " 214.0 48.5 0 0"));
                transition(Stage.P1_03_ABA_CHECK_FAR);
            }
            case P1_03_ABA_CHECK_FAR -> {
                if (!nearLock(client) || !isSectionEmpty(client, farNode)) {
                    if (stageTicks > 200) {
                        CompileRaceBarrier.clear();
                        throw new IllegalStateException("P1-03 setup failed: far section (" + farSx + ",13,5) did not settle empty");
                    }
                    return;
                }
                RenderSection farSlot = sectionAt(client, farNode);
                if (farSlot != capturedSlot || capturedSlot.getSectionNode() != farNode) {
                    CompileRaceBarrier.clear();
                    throw new IllegalStateException("P1-03 setup failed: far section did not reuse the same RenderSection slot (sameSlot="
                        + (farSlot == capturedSlot) + ", node=" + SectionPos.of(capturedSlot.getSectionNode()) + ")");
                }
                int rd = client.options.getEffectiveRenderDistance();
                for (var section : client.levelRenderer.visibleSections()) {
                    long node = section.getSectionNode();
                    if (Math.abs(SectionPos.x(node) - farSx) > rd + 4 || Math.abs(SectionPos.z(node) - 3) > rd + 4) {
                        CompileRaceBarrier.clear();
                        throw new IllegalStateException("P1-03 REGRESSION: stale origin remained visible after far TP: " + SectionPos.of(node));
                    }
                }
                // Teleport back to A with a 6-quad gold block (distinct from Task 1's paused 54-quad 3x3x3 stone).
                setLock(8.5, 214.0, 48.5, 0.0F, 0.0F);
                execute(client, 0, 0, 3, 6, List.of(
                    "fill 7 213 83 9 215 85 minecraft:air",
                    "setblock 8 214 84 minecraft:gold_block",
                    "tp @a 8.5 214.0 48.5 0 0"));
                transition(Stage.P1_03_ABA_CHECK_RETURN);
            }
            case P1_03_ABA_CHECK_RETURN -> {
                if (!nearLock(client) || !client.level.getBlockState(new BlockPos(8, 214, 84)).is(Blocks.GOLD_BLOCK)
                    || !hasSectionSolidQuads(client, P1_03_LOCAL, 6)) {
                    if (stageTicks > 200) {
                        CompileRaceBarrier.clear();
                        throw new IllegalStateException("P1-03 setup failed: ABA return to A did not publish 6-quad gold block");
                    }
                    return;
                }
                RenderSection returnedSlot = sectionAt(client, P1_03_LOCAL);
                if (returnedSlot != capturedSlot || capturedSlot.getSectionNode() != P1_03_LOCAL) {
                    CompileRaceBarrier.clear();
                    throw new IllegalStateException("P1-03 setup failed: ABA return did not map back onto captured slot");
                }
                CompileRaceBarrier.releaseAndAwait();
                transition(Stage.P1_03_ABA_VERIFY);
            }
            case P1_03_ABA_VERIFY -> {
                if (!settled(client)) {
                    stable = 0;
                    return;
                }
                if (++stable < 8) {
                    return;
                }
                assertSectionSolidQuads(client, P1_03_LOCAL, 6, "P1-03 REGRESSION: stale pre-ABA upload overwrote returned A slot");
                checkNoErrors();
                execute(client, 0, 0, 5, 5, List.of("setblock 8 214 84 minecraft:air"));
                transition(Stage.P1_03_VIEWAREA_PREP);
            }
            case P1_03_VIEWAREA_PREP -> {
                if (!client.level.getBlockState(new BlockPos(8, 214, 84)).isAir() || !settled(client)
                    || !isSectionEmpty(client, P1_03_LOCAL)) {
                    stable = 0;
                    return;
                }
                // Race 3D: pause a compile on old ViewArea slot, call allChanged() to retire the old ViewArea,
                // then release the stale task after the new ViewArea settles empty.
                capturedSlot = sectionAt(client, P1_03_LOCAL);
                CompileRaceBarrier.arm(CompileRaceBarrier.Point.BEFORE_UPLOAD, capturedSlot);
                execute(client, 0, 0, 5, 5, List.of("fill 7 213 83 9 215 85 minecraft:stone"));
                transition(Stage.P1_03_VIEWAREA_WAIT_PAUSE);
            }
            case P1_03_VIEWAREA_WAIT_PAUSE -> {
                if (!CompileRaceBarrier.arrived()) {
                    if (stageTicks > 100) {
                        CompileRaceBarrier.clear();
                        throw new IllegalStateException("P1-03 setup failed: ViewArea retirement task did not reach BEFORE_UPLOAD barrier");
                    }
                    return;
                }
                execute(client, 0, 0, 5, 5, List.of("fill 7 213 83 9 215 85 minecraft:air"));
                transition(Stage.P1_03_VIEWAREA_REBUILD);
            }
            case P1_03_VIEWAREA_REBUILD -> {
                if (!client.level.getBlockState(new BlockPos(8, 214, 84)).isAir()) {
                    return;
                }
                if (sectionAt(client, P1_03_LOCAL) == capturedSlot) {
                    client.levelExtractor.allChanged();
                    return;
                }
                if (!isSectionEmpty(client, P1_03_LOCAL)) {
                    if (stageTicks > 160) {
                        CompileRaceBarrier.clear();
                        throw new IllegalStateException("P1-03 setup failed: new ViewArea section did not settle empty");
                    }
                    return;
                }
                CompileRaceBarrier.releaseAndAwait();
                transition(Stage.P1_03_VIEWAREA_VERIFY);
            }
            case P1_03_VIEWAREA_VERIFY -> {
                if (!settled(client)) {
                    stable = 0;
                    return;
                }
                if (++stable < 8) {
                    return;
                }
                assertSectionEmpty(client, P1_03_LOCAL, "P1-03 REGRESSION: retired ViewArea upload leaked into new section");
                checkNoErrors();
                LOGGER.info("Regression P1-03 verified (emptyRace, outOfOrderUpload, sameSlotABA farSx={}, viewAreaRetire clean)", farSx);
                transition(Stage.P1_04_SETUP);
            }
            case P1_04_SETUP -> {
                if (!production) {
                    LOGGER.info("Regression P1-04 live MDI fallback skipped (reference mode)");
                    transition(Stage.P2_04_SETUP);
                    return;
                }
                setLock(8.5, 214.0, 128.5, 0.0F, 12.0F);
                execute(client, 0, 1, 5, 9, List.of(
                    "fill 6 213 82 10 215 86 minecraft:air",
                    "fill 4 212 128 12 212 138 minecraft:smooth_stone",
                    "fill 4 213 128 12 217 138 minecraft:air",
                    "fill 5 213 132 11 213 136 minecraft:glass",
                    "fill 6 213 133 10 213 135 minecraft:water",
                    "fill 6 214 132 10 215 132 minecraft:blue_stained_glass",
                    "setblock 8 214 134 minecraft:gold_block",
                    "setblock 5 214 133 minecraft:oak_leaves[persistent=true]",
                    "tp @a 8.5 214.0 128.5 0 12"));
                transition(Stage.P1_04_BASELINE);
            }
            case P1_04_BASELINE -> {
                var stats = SceneTelemetry.latest();
                if (!nearLock(client) || !settled(client) || stats == null || stats.translucent() == 0 || stats.solid() == 0) {
                    stable = 0;
                    return;
                }
                if (++stable < 15) {
                    return;
                }
                p104BaselineRgb = readCenterPixel(client);
                p104FirstNonMdiDiff = -1;
                p104FirstRecoverDiff = -1;
                separateDrawsObserved = 0;
                orderedTranslucentObserved = 0;
                checkFirstNonMdiFrame = true;
                mdiOverride = Boolean.FALSE;
                transition(Stage.P1_04_NON_MDI);
            }
            case P1_04_NON_MDI -> {
                checkNoErrors();
                if (stageTicks < 8) {
                    return;
                }
                if (checkFirstNonMdiFrame || separateDrawsObserved == 0) {
                    throw new IllegalStateException("P1-04 setup failed: DrawSeparate never executed under MDI=false");
                }
                int[] nonMdiRgb = readCenterPixel(client);
                int diff = maxChannelDiff(p104BaselineRgb, nonMdiRgb);
                if (diff > 12) {
                    throw new IllegalStateException("P1-04 REGRESSION: non-MDI center pixel diverged from MDI baseline (diff=" + diff
                        + " baseline=" + rgbText(p104BaselineRgb) + " nonMdi=" + rgbText(nonMdiRgb) + ")");
                }
                if (ExtractionProfile.current().customTerrainLayout()) {
                    String status = SceneTelemetry.status();
                    if (!status.contains(" L3 ") || !status.contains("veto=none")) {
                        throw new IllegalStateException("P1-04 REGRESSION: custom terrain layout dropped L3 or vetoed on MDI=false: " + status);
                    }
                }
                checkFirstRecoverFrame = true;
                mdiOverride = Boolean.TRUE;
                transition(Stage.P1_04_RECOVER);
            }
            case P1_04_RECOVER -> {
                checkNoErrors();
                if (stageTicks < 8) {
                    return;
                }
                if (checkFirstRecoverFrame || (orderedTranslucentObserved == 0 && Boolean.getBoolean("luciora.world.managed"))) {
                    throw new IllegalStateException("P1-04 REGRESSION: ordered translucent did not recover after MDI false->true");
                }
                int[] recoveredRgb = readCenterPixel(client);
                int diff = maxChannelDiff(p104BaselineRgb, recoveredRgb);
                if (diff > 12) {
                    throw new IllegalStateException("P1-04 REGRESSION: recovered MDI pixel diverged (diff=" + diff
                        + " baseline=" + rgbText(p104BaselineRgb) + " recovered=" + rgbText(recoveredRgb) + ")");
                }
                if (ExtractionProfile.current().customTerrainLayout()) {
                    String status = SceneTelemetry.status();
                    if (!status.contains(" L3 ") || !status.contains("veto=none")) {
                        throw new IllegalStateException("P1-04 REGRESSION: custom terrain layout failed recovery: " + status);
                    }
                }
                mdiOverride = null;
                LOGGER.info("Regression P1-04 verified (layout={} separateFrames={} recoveredOrdered={} firstNonMdiDiff={} firstRecoverDiff={} steadyDiff={})",
                    ExtractionProfile.current().terrainLayoutName(), separateDrawsObserved, orderedTranslucentObserved,
                    p104FirstNonMdiDiff, p104FirstRecoverDiff, diff);
                transition(Stage.P2_04_SETUP);
            }
            case P2_04_SETUP -> {
                // High-altitude isolated sky studio (y=250, pitch=-45 deg): every frustum ray in all 4 rotated views
                // rises above y=250, so ONLY behind-camera section (0,17,10) at z=175, y=272..285 enters rotation=2.
                setLock(8.5, 250.0, 200.5, 180.0F, -45.0F);
                execute(client, 0, 1, 8, 14, List.of(
                    "fill 4 212 128 12 217 138 minecraft:air",
                    "fill 0 256 160 15 287 239 minecraft:air",
                    "fill 2 272 175 14 278 175 minecraft:smooth_stone",
                    "fill 2 279 175 14 285 175 minecraft:oak_leaves[persistent=true]",
                    "tp @a 8.5 250.0 200.5 180 -45"));
                transition(Stage.P2_04_WARM_BOTH);
            }
            case P2_04_WARM_BOTH -> {
                if (!nearLock(client) || !settled(client) || !isVisible(client, P2_04_BEHIND)
                    || layerQuads(client, P2_04_BEHIND, ChunkSectionLayer.SOLID) == 0
                    || layerQuads(client, P2_04_BEHIND, ChunkSectionLayer.CUTOUT) == 0) {
                    stable = 0;
                    return;
                }
                if (++stable < 10) {
                    return;
                }
                setLock(8.5, 250.0, 200.5, 0.0F, -45.0F);
                depthCallsStart = -1;
                transition(Stage.P2_04_SKY_BOTH);
            }
            case P2_04_SKY_BOTH -> {
                checkNoErrors();
                if (stageTicks < 6) {
                    return;
                }
                if (isVisible(client, P2_04_BEHIND)) {
                    throw new IllegalStateException("P2-04 setup failed: behind-camera section (0,17,10) still in main frustum");
                }
                var stats = SceneTelemetry.latest();
                if (production && stats != null && stats.sections() != 0) {
                    throw new IllegalStateException("P2-04 setup failed: high-altitude sky view expected 0 visible main sections, got " + stats.sections());
                }
                if (depthCallsStart < 0) {
                    depthCallsStart = ProbeStats.depthCalls();
                    depthRecordsStart = ProbeStats.depthRecords();
                    solidDepthPassesStart = ProbeStats.solidDepthPasses();
                    cutoutDepthPassesStart = ProbeStats.cutoutDepthPasses();
                    return;
                }
                if (stageTicks < 30) {
                    return;
                }
                if (production && stats != null && stats.residentSections() <= stats.sections()) {
                    throw new IllegalStateException("P2-04 REGRESSION: behind-camera sections not retained in resident set: " + stats);
                }
                long deltaCalls = ProbeStats.depthCalls() - depthCallsStart;
                long deltaRecords = ProbeStats.depthRecords() - depthRecordsStart;
                bothSolidDepthPasses = ProbeStats.solidDepthPasses() - solidDepthPassesStart;
                bothCutoutDepthPasses = ProbeStats.cutoutDepthPasses() - cutoutDepthPassesStart;
                if (production && Boolean.getBoolean("luciora.world.managed") && SceneTelemetry.depthViews() >= 4
                    && (deltaCalls <= 0 || deltaRecords <= 0 || bothSolidDepthPasses <= 0 || bothCutoutDepthPasses <= 0)) {
                    throw new IllegalStateException("P2-04 REGRESSION: sky-facing extra depth missed SOLID or CUTOUT (calls="
                        + deltaCalls + " records=" + deltaRecords
                        + " solidPasses=" + bothSolidDepthPasses + " cutoutPasses=" + bothCutoutDepthPasses + ")");
                }
                transition(Stage.P2_04_REMOVE_SOLID);
            }
            case P2_04_REMOVE_SOLID -> {
                // Remove SOLID stone while keeping CUTOUT oak leaves to prove CUTOUT alone is synthesized in rotation=2.
                setLock(8.5, 250.0, 200.5, 180.0F, -45.0F);
                execute(client, 0, 1, 10, 11, List.of("fill 2 272 175 14 278 175 minecraft:air"));
                transition(Stage.P2_04_WARM_CUTOUT_ONLY);
            }
            case P2_04_WARM_CUTOUT_ONLY -> {
                if (!client.level.getBlockState(new BlockPos(8, 275, 175)).isAir() || !settled(client)
                    || !isVisible(client, P2_04_BEHIND)
                    || layerQuads(client, P2_04_BEHIND, ChunkSectionLayer.SOLID) != 0
                    || layerQuads(client, P2_04_BEHIND, ChunkSectionLayer.CUTOUT) == 0) {
                    stable = 0;
                    return;
                }
                if (++stable < 10) {
                    return;
                }
                setLock(8.5, 250.0, 200.5, 0.0F, -45.0F);
                depthCallsStart = -1;
                transition(Stage.P2_04_SKY_CUTOUT_ONLY);
            }
            case P2_04_SKY_CUTOUT_ONLY -> {
                checkNoErrors();
                if (stageTicks < 8) {
                    return;
                }
                if (isVisible(client, P2_04_BEHIND)) {
                    throw new IllegalStateException("P2-04 cutout-only setup failed: section still in main frustum");
                }
                var stats = SceneTelemetry.latest();
                if (production && stats != null && stats.sections() != 0) {
                    throw new IllegalStateException("P2-04 cutout-only setup failed: expected 0 main sections, got " + stats.sections());
                }
                if (depthCallsStart < 0) {
                    depthCallsStart = ProbeStats.depthCalls();
                    depthRecordsStart = ProbeStats.depthRecords();
                    solidDepthPassesStart = ProbeStats.solidDepthPasses();
                    cutoutDepthPassesStart = ProbeStats.cutoutDepthPasses();
                    return;
                }
                if (stageTicks < 32) {
                    return;
                }
                long deltaCalls = ProbeStats.depthCalls() - depthCallsStart;
                long deltaRecords = ProbeStats.depthRecords() - depthRecordsStart;
                long deltaSolidPasses = ProbeStats.solidDepthPasses() - solidDepthPassesStart;
                long deltaCutoutPasses = ProbeStats.cutoutDepthPasses() - cutoutDepthPassesStart;
                if (production && Boolean.getBoolean("luciora.world.managed") && SceneTelemetry.depthViews() >= 4
                    && (deltaCalls <= 0 || deltaRecords <= 0 || deltaSolidPasses != 0 || deltaCutoutPasses <= 0)) {
                    throw new IllegalStateException("P2-04 REGRESSION: cutout-only sky extra depth failed (calls="
                        + deltaCalls + " records=" + deltaRecords
                        + " solidPasses=" + deltaSolidPasses + " cutoutPasses=" + deltaCutoutPasses + ")");
                }
                LOGGER.info("Regression P2-04 verified (resident={} visible={} bothSolidPasses={} bothCutoutPasses={} cutoutOnlySolidPasses={} cutoutOnlyCutoutPasses={} cutoutOnlyCalls={} cutoutOnlyRecords={})",
                    stats == null ? 0 : stats.residentSections(), stats == null ? 0 : stats.sections(),
                    bothSolidDepthPasses, bothCutoutDepthPasses, deltaSolidPasses, deltaCutoutPasses, deltaCalls, deltaRecords);
                transition(Stage.CLEANUP);
            }
            case CLEANUP -> {
                CompileRaceBarrier.clear();
                mdiOverride = null;
                lockPose = false;
                execute(client, 0, 1, 10, 11, List.of(
                    "fill 2 272 175 14 285 175 minecraft:air",
                    "gamemode creative @a"));
                transition(Stage.DONE);
            }
            case DONE -> {
                if (production && Boolean.getBoolean("luciora.world.managed")) {
                    LOGGER.info("Scene contract {}", ProbeStats.contract());
                    LOGGER.info("Retired world draws {}", ProbeStats.verifyRetired());
                }
                LOGGER.info("Terrain regression complete {}", production ? ProbeStats.summary() : "reference");
                client.stop();
            }
        }
    }

    private void setLock(double x, double y, double z, float yaw, float pitch) {
        lockX = x;
        lockY = y;
        lockZ = z;
        lockYaw = yaw;
        lockPitch = pitch;
        lockPose = true;
    }

    private boolean nearLock(Minecraft client) {
        var player = client.player;
        return Math.abs(player.getX() - lockX) < 0.25
            && Math.abs(player.getY() - lockY) < 0.25
            && Math.abs(player.getZ() - lockZ) < 0.25;
    }

    private void transition(Stage next) {
        stage = next;
        stageTicks = 0;
        stable = 0;
    }

    private boolean settled(Minecraft client) {
        return occlusionSettled(client.levelRenderer.sectionOcclusionGraph()) && client.levelRenderer.hasRenderedAllSections();
    }

    private void checkNoErrors() {
        if (!production) {
            return;
        }
        var stats = SceneTelemetry.latest();
        if (stats != null && (stats.errors() != 0 || stats.accepted() != stats.frame())) {
            throw new IllegalStateException("Scene validation error during terrain regression: " + stats);
        }
    }

    private static boolean chunksLoaded(Minecraft client, int minCx, int maxCx, int minCz, int maxCz) {
        var source = client.level.getChunkSource();
        for (int cx = minCx; cx <= maxCx; cx++) {
            for (int cz = minCz; cz <= maxCz; cz++) {
                if (!source.hasChunk(cx, cz)) {
                    return false;
                }
            }
        }
        return true;
    }

    private static boolean hasCompiledMesh(Minecraft client, long sectionNode) {
        var section = sectionAt(client, sectionNode);
        return section != null && section.getSectionNode() == sectionNode
            && !section.hasCompileTaskScheduled()
            && section.getSectionMesh() != CompiledSectionMesh.UNCOMPILED;
    }

    private static boolean isVisible(Minecraft client, long sectionNode) {
        for (var section : client.levelRenderer.visibleSections()) {
            if (section.getSectionNode() == sectionNode) {
                return true;
            }
        }
        return false;
    }

    private static RenderSection sectionAt(Minecraft client, long sectionNode) {
        var area = client.levelRenderer.viewArea();
        return area == null ? null : area.getRenderSectionAt(SectionPos.of(sectionNode).origin());
    }

    private static int layerQuads(Minecraft client, long sectionNode, ChunkSectionLayer layer) {
        var section = sectionAt(client, sectionNode);
        if (section == null || section.getSectionNode() != sectionNode || section.hasCompileTaskScheduled()) {
            return 0;
        }
        var draw = section.getSectionMesh().getSectionDraw(layer);
        return draw == null ? 0 : draw.indexCount() / 6;
    }

    private static boolean isSectionEmpty(Minecraft client, long sectionNode) {
        var section = sectionAt(client, sectionNode);
        if (section == null || section.getSectionNode() != sectionNode || section.hasCompileTaskScheduled()) {
            return false;
        }
        var mesh = section.getSectionMesh();
        if (mesh == CompiledSectionMesh.UNCOMPILED) {
            return false;
        }
        return mesh == CompiledSectionMesh.EMPTY || (mesh instanceof CompiledSectionMesh compiled && !compiled.hasRenderableLayers());
    }

    private static void assertSectionEmpty(Minecraft client, long sectionNode, String message) {
        var section = sectionAt(client, sectionNode);
        if (section == null || section.getSectionNode() != sectionNode || section.hasCompileTaskScheduled()) {
            throw new IllegalStateException(message + " (section=" + section + ", compiling=" + (section != null && section.hasCompileTaskScheduled()) + ")");
        }
        var mesh = section.getSectionMesh();
        if (mesh == CompiledSectionMesh.UNCOMPILED) {
            throw new IllegalStateException(message + " (mesh is UNCOMPILED, not EMPTY)");
        }
        if (mesh != CompiledSectionMesh.EMPTY && (!(mesh instanceof CompiledSectionMesh compiled) || compiled.hasRenderableLayers())) {
            throw new IllegalStateException(message + " (solidQuads=" + layerQuads(client, sectionNode, ChunkSectionLayer.SOLID) + ")");
        }
    }

    private static boolean hasSectionSolidQuads(Minecraft client, long sectionNode, int expectedQuads) {
        var section = sectionAt(client, sectionNode);
        if (section == null || section.getSectionNode() != sectionNode || section.hasCompileTaskScheduled()) {
            return false;
        }
        var mesh = section.getSectionMesh();
        if (!(mesh instanceof CompiledSectionMesh compiled)) {
            return false;
        }
        var draw = compiled.getSectionDraw(ChunkSectionLayer.SOLID);
        return draw != null && draw.indexCount() / 6 == expectedQuads;
    }

    private static void assertSectionSolidQuads(Minecraft client, long sectionNode, int expectedQuads, String message) {
        var section = sectionAt(client, sectionNode);
        if (section == null || section.getSectionNode() != sectionNode || section.hasCompileTaskScheduled()) {
            throw new IllegalStateException(message + " (section=" + section + ", compiling=" + (section != null && section.hasCompileTaskScheduled()) + ")");
        }
        var mesh = section.getSectionMesh();
        int quads = mesh instanceof CompiledSectionMesh compiled && compiled.getSectionDraw(ChunkSectionLayer.SOLID) != null
            ? compiled.getSectionDraw(ChunkSectionLayer.SOLID).indexCount() / 6
            : -1;
        if (quads != expectedQuads) {
            throw new IllegalStateException(message + " (expected=" + expectedQuads + ", actual=" + quads + ", mesh=" + mesh + ")");
        }
    }

    private static LongOpenHashSet captureRenderableSections(Minecraft client) {
        var visible = client.levelRenderer.visibleSections();
        var result = new LongOpenHashSet(visible.size());
        for (int i = 0; i < visible.size(); i++) {
            var section = visible.get(i);
            if (section.getSectionMesh() instanceof CompiledSectionMesh compiled && compiled.hasRenderableLayers()) {
                result.add(section.getSectionNode());
            }
        }
        return result;
    }

    private static int countAdded(LongOpenHashSet before, LongOpenHashSet after) {
        int added = 0;
        var it = after.iterator();
        while (it.hasNext()) {
            if (!before.contains(it.nextLong())) {
                added++;
            }
        }
        return added;
    }

    private static int[] readCenterPixel(Minecraft client) {
        var device = RenderSystem.getDevice();
        var texture = client.gameRenderer.mainRenderTarget().getColorTexture();
        int x = texture.getWidth(0) / 2;
        int y = texture.getHeight(0) / 2;
        try (var buffer = device.createBuffer(() -> "Probe.CenterPixel", GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 4)) {
            var encoder = device.createCommandEncoder();
            encoder.copyTextureToBuffer(texture, buffer, 0, 0, x, y, 1, 1);
            try (var fence = encoder.createFence()) {
                encoder.submit();
                if (!fence.awaitCompletion(GpuFence.NO_TIMEOUT)) {
                    throw new IllegalStateException("Center pixel readback timeout");
                }
            }
            try (var view = buffer.map(true, false)) {
                return new int[] {
                    Byte.toUnsignedInt(view.data().get(0)),
                    Byte.toUnsignedInt(view.data().get(1)),
                    Byte.toUnsignedInt(view.data().get(2))
                };
            }
        }
    }

    private static int maxChannelDiff(int[] a, int[] b) {
        return Math.max(Math.abs(a[0] - b[0]), Math.max(Math.abs(a[1] - b[1]), Math.abs(a[2] - b[2])));
    }

    private static String rgbText(int[] rgb) {
        return "(" + rgb[0] + "," + rgb[1] + "," + rgb[2] + ")";
    }

    private void execute(Minecraft client, int minCx, int maxCx, int minCz, int maxCz, List<String> commands) {
        var server = client.getSingleplayerServer();
        pending = true;
        server.execute(() -> {
            for (int cx = minCx; cx <= maxCx; cx++) {
                for (int cz = minCz; cz <= maxCz; cz++) {
                    server.overworld().getChunk(cx, cz);
                }
            }
            var source = server.createCommandSourceStack().withSuppressedOutput();
            for (String command : commands) {
                server.getCommands().performPrefixedCommand(source, command);
            }
            pending = false;
        });
    }
}
