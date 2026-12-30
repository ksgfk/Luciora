package dev.luciora.client;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import dev.luciora.bridge.Capabilities;
import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.bridge.SceneFrameWriter.TerrainUploadPhase;
import dev.luciora.client.config.LucioraConfig;
import dev.luciora.client.material.PbrAtlases;
import dev.luciora.client.renderpearl.CanvasPolicy;
import dev.luciora.client.renderpearl.CanvasPolicy.CanvasVetoReason;
import dev.luciora.client.renderpearl.CommandTape;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.rhi.NativeRenderer.TransparencyModel;
import dev.luciora.client.terrain.GpuWorldScene;
import dev.luciora.client.terrain.TerrainGate;
import dev.luciora.client.terrain.TerrainResidency;
import dev.luciora.client.terrain.TerrainSource;
import dev.luciora.client.world.DrawCapture;
import dev.luciora.client.world.DrawPolicy;
import dev.luciora.client.world.ModelCapture;
import dev.luciora.client.world.Pipelines;
import dev.luciora.diagnostics.ExtractionProfile;
import dev.luciora.diagnostics.LucioraDiagnostics;
import dev.luciora.diagnostics.SceneTelemetry;
import java.lang.foreign.MemorySegment;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;
import net.minecraft.client.Minecraft;
import net.minecraft.client.TextureFilteringMethod;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.state.OptionsRenderState;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.client.renderer.state.level.SkyRenderState;
import net.minecraft.data.AtlasIds;
import net.minecraft.util.Util;
import net.minecraft.world.level.dimension.DimensionType;
import net.minecraft.world.level.material.FogType;
import org.joml.Matrix4f;

public final class WorldScene {
    public static final boolean MANAGED = LucioraConfig.current().managedWorld();
    private static int[] meshIndices = new int[256];

    public static int meshIndices(int mesh) {
        return mesh > 0 && mesh < meshIndices.length ? meshIndices[mesh] : 0;
    }

    public static void restoreVertices(CommandTape tape, GpuBufferSlice slice, int base) {
        ModelCapture.restore(tape, slice, base);
    }

    public static MemorySegment instances(int kind, int count, int base) {
        return DrawCapture.instances(kind, count, base);
    }

    static void mesh(int id, int quads, float[] vertices) {
        if (!MANAGED || !(RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device)) {
            return;
        }
        if (id >= meshIndices.length) {
            meshIndices = Arrays.copyOf(meshIndices, Math.max(id + 1, 2 * meshIndices.length));
        }
        if (vertices == null) {
            if (meshIndices[id] != 0) {
                device.nativeRenderer().removeModelMesh(id + 16);
                meshIndices[id] = 0;
            }
            return;
        }
        var packed = ByteBuffer.allocate(quads * 96).order(ByteOrder.nativeOrder());
        for (int i = 0; i < vertices.length; i += 8) {
            packed.putFloat(vertices[i]).putFloat(vertices[i + 1]).putFloat(vertices[i + 2]);
            packed.putFloat(vertices[i + 6]).putFloat(vertices[i + 7]);
            for (int axis = 3; axis < 6; ++axis) {
                packed.put((byte)(Math.clamp(vertices[i + axis], -1.0F, 1.0F) * 127.0F));
            }
            packed.put((byte)0);
        }
        device.nativeRenderer().upsertModelMesh(id + 16, packed.array(), 4 * quads, 6 * quads);
        meshIndices[id] = 6 * quads;
    }

    public static int drawDomain() {
        return DrawCapture.domain();
    }

    static final SceneFrameWriter WRITER = new SceneFrameWriter();
    private static TerrainSource activeTerrain = TerrainSource.current();
    private static final Matrix4f INVERSE = new Matrix4f();
    private static final float[] MATRICES = new float[48];
    private static final float[] FOG = new float[8];
    private static CameraRenderState pending;
    private static GpuBufferSlice worldProjection;
    private static boolean active;
    private static boolean indirectTerrain;
    private static boolean previousIndirect;
    private static boolean managedTerrainFrame;
    private static int frameElidedLayers;
    private static int terrainLayers;
    private static int previousLayers;
    private static boolean ordered;
    private static boolean wireframe;
    private static int capabilities;
    private static boolean report = true;

    public static boolean supportsZeroBaseTerrain(RenderPipeline pipeline, ShaderSource source) {
        return Pipelines.supportsZeroBaseTerrain(pipeline, source);
    }

    public static boolean trusted(RenderPipeline pipeline, ShaderSource source) {
        return Pipelines.trusted(pipeline, source);
    }

    public static boolean crumblingOverlay(RenderPipeline pipeline, ShaderSource source) {
        return Pipelines.crumblingOverlay(pipeline, source);
    }

    private static boolean nativeWireframe() {
        return RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device && device.getDeviceInfo().features().wireframeFillMode();
    }

    public static boolean customTerrainLayout() {
        return GpuWorldScene.current() != null && ExtractionProfile.current().customTerrainLayout();
    }

    public static boolean blocksForeignTerrainBuffer(GpuBuffer buffer) {
        return GpuWorldScene.isPrivateTerrainBuffer(buffer);
    }

    public static void vetoTerrain(String reason) {
        TerrainGate.veto(reason);
    }

    public static boolean terrainAllowElision() {
        return TerrainGate.allowElision();
    }

    public static boolean managedTerrain() {
        return active && managedTerrainFrame && DrawCapture.terrain();
    }

    public static boolean indirectTerrain() {
        return indirectTerrain;
    }

    public static boolean inTerrainScope() {
        return active && DrawCapture.terrain();
    }

    public static int terrainPassGeneration() {
        return DrawCapture.terrainPassGeneration();
    }

    public static void reload() {
        terrainLayers = previousLayers = 0;
        frameElidedLayers = 0;
        ordered = false;
        indirectTerrain = false;
        previousIndirect = false;
        managedTerrainFrame = false;
        report = true;
    }

    private static final int CANVAS_LOG_BURST = 8;
    private static final long CANVAS_LOG_REFILL_FRAMES = 60L;

    private static boolean canvasLinearEnabled;
    private static boolean canvasObserved;
    private static boolean linearFrame;
    private static CanvasVetoReason canvasVetoReason = CanvasVetoReason.NONE;
    private static String canvasVetoPipeline;
    private static String canvasVetoDetail;
    private static boolean canvasHasAttachmentDetails;
    private static int canvasAttachmentColors;
    private static int canvasAttachmentDepth;
    private static boolean canvasAttachmentPaired;
    private static boolean canvasAttachmentLoad;
    private static boolean canvasAttachmentClear;
    private static boolean canvasAttachmentStore;
    private static boolean canvasAttachmentTiled;
    private static GpuFormat canvasAttachmentFormat;
    private static int canvasAttachmentMips;
    private static int canvasProjectionMatches;
    private static long consecutiveFallbackFrames;
    private static long canvasObservations;
    private static int canvasLogTokens = CANVAS_LOG_BURST;
    private static long canvasLogLastRefill;
    private static int suppressedCanvasLogs;
    private static CanvasVetoReason pendingPreviousReason = CanvasVetoReason.NONE;
    private static long pendingPreviousFallbackFrames;

    public static void canvasMode(boolean linear) {
        canvasLinearEnabled = linear;
        canvasObserved = false;
        linearFrame = false;
        canvasVetoReason = CanvasVetoReason.NONE;
        canvasVetoPipeline = null;
        canvasVetoDetail = null;
        canvasHasAttachmentDetails = false;
        canvasAttachmentFormat = null;
        canvasProjectionMatches = 0;
        consecutiveFallbackFrames = 0L;
        canvasObservations = 0L;
        canvasLogTokens = CANVAS_LOG_BURST;
        canvasLogLastRefill = 0L;
        suppressedCanvasLogs = 0;
        pendingPreviousReason = CanvasVetoReason.NONE;
        pendingPreviousFallbackFrames = 0L;
    }

    public static boolean linearFrame() {
        return linearFrame;
    }

    public static CanvasVetoReason canvasVetoReason() {
        return canvasVetoReason;
    }

    public static String canvasVetoPipeline() {
        return canvasVetoPipeline;
    }

    public static long consecutiveFallbackFrames() {
        return consecutiveFallbackFrames;
    }

    private static String pipeline() {
        return RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device ? device.worldPipeline() : "mojang";
    }

    public static long opaqueDescriptor() {
        return DrawCapture.opaqueDescriptor();
    }

    public static int wrapped(long draw) {
        return draw >= 0 ? WRITER.draws().wrap(draw) : Capabilities.SAFE_CANVAS_WRAP;
    }

    public static int drawCapabilities(boolean instanced, boolean terrain) {
        if (terrain) {
            return capabilities;
        }
        return instanced ? WRITER.draws().semanticCapabilities() : Capabilities.DRAW_PASSTHROUGH;
    }

    public static void canvas(CanvasVetoReason reason, String pipelineLocation, String detail, int matched) {
        canvasHasAttachmentDetails = false;
        canvasAttachmentFormat = null;
        recordCanvas(reason, pipelineLocation, detail, matched);
    }

    public static void canvasIncompatibleAttachment(String pipelineLocation, int colors, int depth, boolean paired, boolean load, boolean clear, boolean store, boolean tiled, GpuFormat format, int mips, int matched) {
        canvasHasAttachmentDetails = true;
        canvasAttachmentColors = colors;
        canvasAttachmentDepth = depth;
        canvasAttachmentPaired = paired;
        canvasAttachmentLoad = load;
        canvasAttachmentClear = clear;
        canvasAttachmentStore = store;
        canvasAttachmentTiled = tiled;
        canvasAttachmentFormat = format;
        canvasAttachmentMips = mips;
        recordCanvas(CanvasVetoReason.INCOMPATIBLE_ATTACHMENT, pipelineLocation, null, matched);
    }

    private static void recordCanvas(CanvasVetoReason reason, String pipelineLocation, String detail, int matched) {
        CanvasVetoReason effective = reason == null ? CanvasVetoReason.NONE : reason;
        boolean isLinear = effective == CanvasVetoReason.NONE;
        boolean wasObserved = canvasObserved;
        boolean wasLinear = linearFrame;
        CanvasVetoReason previousReason = canvasVetoReason;
        long priorFallbackFrames = consecutiveFallbackFrames;

        boolean transition = !wasObserved
            || isLinear != wasLinear
            || (!isLinear && effective != previousReason);

        canvasObserved = true;
        linearFrame = isLinear;
        canvasProjectionMatches = matched;
        if (isLinear) {
            canvasVetoReason = CanvasVetoReason.NONE;
            canvasVetoPipeline = null;
            canvasVetoDetail = null;
            canvasHasAttachmentDetails = false;
            canvasAttachmentFormat = null;
            consecutiveFallbackFrames = 0L;
        } else {
            canvasVetoReason = effective;
            canvasVetoPipeline = pipelineLocation;
            canvasVetoDetail = detail;
            consecutiveFallbackFrames = priorFallbackFrames + 1L;
        }

        long observation = ++canvasObservations;
        if (!transition && suppressedCanvasLogs == 0) {
            return;
        }

        if (canvasLogTokens < CANVAS_LOG_BURST) {
            long elapsed = observation - canvasLogLastRefill;
            if (elapsed >= CANVAS_LOG_REFILL_FRAMES) {
                long gained = elapsed / CANVAS_LOG_REFILL_FRAMES;
                canvasLogTokens = (int) Math.min(CANVAS_LOG_BURST, canvasLogTokens + gained);
                canvasLogLastRefill += gained * CANVAS_LOG_REFILL_FRAMES;
            }
        }

        if (canvasLogTokens == 0) {
            if (transition) {
                suppressedCanvasLogs++;
                pendingPreviousReason = wasObserved && !wasLinear ? previousReason : CanvasVetoReason.NONE;
                pendingPreviousFallbackFrames = isLinear ? priorFallbackFrames : 0L;
            }
            return;
        }

        if (canvasLogTokens == CANVAS_LOG_BURST) {
            canvasLogLastRefill = observation;
        }
        canvasLogTokens--;

        int suppressed = suppressedCanvasLogs;
        suppressedCanvasLogs = 0;

        CanvasVetoReason logPreviousReason;
        long logPriorFallback;
        if (transition) {
            logPreviousReason = wasObserved && !wasLinear ? previousReason : CanvasVetoReason.NONE;
            logPriorFallback = isLinear ? priorFallbackFrames : 0L;
        } else {
            logPreviousReason = pendingPreviousReason;
            logPriorFallback = pendingPreviousFallbackFrames;
        }
        pendingPreviousReason = CanvasVetoReason.NONE;
        pendingPreviousFallbackFrames = 0L;

        emitCanvasLog(isLinear, effective, logPreviousReason, logPriorFallback, suppressed);
    }

    private static void emitCanvasLog(boolean isLinear, CanvasVetoReason reason, CanvasVetoReason previousReason, long priorFallbackFrames, int suppressed) {
        var message = new StringBuilder(128);
        if (isLinear) {
            message.append("World canvas 0A linear projectionMatches=").append(canvasProjectionMatches)
                .append(" frame=").append(frame)
                .append(" epoch=").append(TerrainResidency.WORLD.epoch())
                .append(" pipeline=none")
                .append(" consecutive0B=0");
            if (priorFallbackFrames > 0L) {
                message.append(" previous0B=").append(priorFallbackFrames);
            }
            if (previousReason != CanvasVetoReason.NONE) {
                message.append(" previousReason=").append(previousReason.name());
            }
        } else {
            message.append("World canvas 0B LDR reason=").append(reason.name());
            if (previousReason != CanvasVetoReason.NONE && previousReason != reason) {
                message.append(" previousReason=").append(previousReason.name());
            }
            message.append(" frame=").append(frame)
                .append(" epoch=").append(TerrainResidency.WORLD.epoch())
                .append(" pipeline=").append(canvasVetoPipeline != null ? canvasVetoPipeline : "none")
                .append(" consecutive0B=").append(consecutiveFallbackFrames);
            if (canvasVetoDetail != null && !canvasVetoDetail.isEmpty()) {
                message.append(" detail=").append(canvasVetoDetail);
            } else if (canvasHasAttachmentDetails) {
                message.append(" detail=");
                CanvasPolicy.appendAttachmentDetails(message, canvasAttachmentColors, canvasAttachmentDepth, canvasAttachmentPaired, canvasAttachmentLoad, canvasAttachmentClear, canvasAttachmentStore, canvasAttachmentTiled, canvasAttachmentFormat, canvasAttachmentMips);
            }
        }
        if (suppressed > 0) {
            message.append(" suppressed=").append(suppressed);
        }
        LucioraDiagnostics.info(message.toString());
    }

    public static String canvasStatus() {
        if (!canvasObserved) {
            return canvasLinearEnabled ? "0B observation" : "LDR passthrough";
        }
        if (linearFrame) {
            return "0A linear projectionMatches=" + canvasProjectionMatches;
        }
        var reason = canvasVetoReason;
        if (reason == CanvasVetoReason.TILED_OIT) {
            return "0B LDR Tiled OIT";
        }
        var pipeline = canvasVetoPipeline;
        var detail = canvasVetoDetail;
        var status = new StringBuilder("0B LDR ");
        if (pipeline != null) {
            status.append(pipeline).append(' ');
        }
        status.append(reason.name());
        if (detail != null && !detail.isEmpty()) {
            status.append(" (").append(detail).append(')');
        } else if (canvasHasAttachmentDetails) {
            status.append(" (");
            CanvasPolicy.appendAttachmentDetails(status, canvasAttachmentColors, canvasAttachmentDepth, canvasAttachmentPaired, canvasAttachmentLoad, canvasAttachmentClear, canvasAttachmentStore, canvasAttachmentTiled, canvasAttachmentFormat, canvasAttachmentMips);
            status.append(')');
        }
        return status.toString();
    }

    private static String domain(int id) {
        return "0x" + Integer.toHexString(WRITER.draws().capabilities(id));
    }

    public static String status() {
        var source = TerrainSource.current();
        int level = source.available() && GpuWorldScene.current() != null ? 3 : source.available() && MANAGED && TerrainGate.allowElision() && previousLayers != 0 ? 2 : 1;
        return "backend=" + LucioraConfig.current().backend() + " pipeline=" + pipeline() + " layout=" + ExtractionProfile.current().terrainLayoutName() + " terrain=" + source.getClass().getSimpleName() + " L" + level + " capabilities=0x" + Integer.toHexString(capabilities) + " lit=" + domain(DrawPolicy.LIT) + " vfx=" + domain(DrawPolicy.VFX) + " ui=" + domain(DrawPolicy.UI) + " hand=" + domain(DrawPolicy.VIEW_MODEL) + " " + LucioraGpuDevice.registrationStats() + " canvas=" + canvasStatus() + " " + ModelCapture.bakeStats() + " veto=" + TerrainGate.evidence();
    }

    public static void terrainLayer(int layer) {
        if (active) {
            if (layer == 1 || layer == 2) {
                terrainLayers |= 1 << (layer - 1);
            }
            if (layer >= 1 && layer <= 3) {
                var terrainObserver = SceneTelemetry.terrainObserver();
                if (terrainObserver != null) {
                    terrainObserver.renderedTerrainLayer(layer - 1);
                }
            }
        }
    }

    public static void unmanagedTerrainLayer(int layer, int draws) {
        if (active && layer >= 1 && layer <= 3 && draws > 0) {
            var terrainObserver = SceneTelemetry.terrainObserver();
            if (terrainObserver != null) {
                terrainObserver.renderedUnmanagedLayer(layer - 1, draws);
            }
        }
    }

    public static boolean orderedTerrain() {
        return ordered;
    }

    public static int elidedTerrainLayers() {
        return active ? frameElidedLayers : 0;
    }

    private static boolean ready;
    private static int warmup;
    private static long frame;
    private static boolean hasPrevTemporal;
    private static double prevCamX;
    private static double prevCamY;
    private static double prevCamZ;
    private static final float[] PREV_PROJECTION = new float[16];
    private static final float[] PREV_VIEW_ROTATION = new float[16];
    private static final float[] UNJITTERED_PROJECTION = new float[16];
    private static final float[] SUN_DIR = new float[3];
    private static final float[] MOON_DIR = new float[3];
    private static final float[] SKY_BASE_COLOR = new float[3];
    private static final float[] PREV_CAM_DELTA = new float[3];
    private static final float[] JITTER_NDC = new float[2];

    private WorldScene() {}

    public static void postWorld() {
        if (RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device) {
            device.phase(LucioraGpuDevice.Phase.POST_WORLD);
        }
    }

    public static void reset() {
        pending = null;
        reload();
        TerrainResidency.WORLD.reset();
        ModelCapture.reset();
        ready = false;
        warmup = 0;
        hasPrevTemporal = false;
        JITTER_NDC[0] = 0.0F;
        JITTER_NDC[1] = 0.0F;
    }

    /** Observe the exact matrix uploaded by GameRenderer, including bobbing and screen effects. */
    public static void projection(Matrix4f projection, GpuBufferSlice slice) {
        worldProjection = slice;
        projection.get(MATRICES, 0);
    }

    public static boolean begin(CameraRenderState camera, float fov) {
        // A new camera can render before its first FOV tick. Never manufacture a projection.
        if (!ready && fov == 0 && !camera.projectionMatrix.isFinite()) {
            if (++warmup == 1) {
                LucioraDiagnostics.info("Waiting for the first camera tick (zero FOV, non-finite projection)");
            }
            return false;
        }
        if (!ready && warmup > 0) {
            LucioraDiagnostics.info("Camera projection initialized after " + warmup + " warmup frames");
        }
        ready = true;
        pending = camera;
        activeTerrain = TerrainSource.current();
        SceneResources.GUARD.begin(activeTerrain.uploadPhase());
        // Vanilla prepares and uploads model groups before extractSectionDrawGroups.
        ModelCapture.begin();
        return true;
    }

    public static void hand(Matrix4f projection, GpuBufferSlice slice) {
        if (active) {
            WRITER.viewModel(projection.get(MATRICES));
            DrawCapture.hand(slice);
        }
    }

    public static void finish() {
        if (active) {
            DrawCapture.end();
            ModelCapture.end();
            var observer = SceneTelemetry.frameObserver();
            if (observer != null) {
                observer.submitting();
            }
            WRITER.worldExtracted();
            if (SceneResources.GUARD.end()) {
                SceneResources.submit();
            } else {
                TerrainResidency.WORLD.reset();
            }
            if (observer != null) {
                observer.submitted(SceneResources.GUARD.errors());
            }
            active = false;
            frameElidedLayers = 0;
        }
    }

    private static float fraction(double coordinate, int block) {
        return Math.min((float)(coordinate - block), Math.nextDown(1.0F));
    }

    private static void view(CameraRenderState camera, boolean improved) {
        camera.viewRotationMatrix.get(MATRICES, 16);
        camera.viewRotationMatrix.invert(INVERSE).get(MATRICES, 32);
        var fog = camera.fogData;
        FOG[0] = fog.color.x;
        FOG[1] = fog.color.y;
        FOG[2] = fog.color.z;
        FOG[3] = fog.color.w;
        FOG[4] = fog.environmentalStart;
        FOG[5] = fog.environmentalEnd;
        FOG[6] = fog.renderDistanceStart;
        FOG[7] = fog.renderDistanceEnd;
        int x = (int)Math.floor(camera.pos.x);
        int y = (int)Math.floor(camera.pos.y);
        int z = (int)Math.floor(camera.pos.z);
        ModelCapture.camera(x, y, z, camera.pos.x - x, camera.pos.y - y, camera.pos.z - z);
        WRITER.view(MATRICES, x, y, z, fraction(camera.pos.x, x), fraction(camera.pos.y, y), fraction(camera.pos.z, z), FOG, camera.cameraEntityPartialTicks, improved);
    }

    public static void extract(OptionsRenderState options, boolean wireframeTerrain) {
        extract(options, wireframeTerrain, null);
    }

    private static void extractEnvironment(Minecraft client, CameraRenderState camera, SkyRenderState sky) {
        var level = client.level;
        int dimFlags = 0;
        float rain = 0.0F;
        float thunder = 0.0F;
        long dayTime = 0L;
        if (level != null) {
            var dim = level.dimensionType();
            if (dim.hasSkyLight()) {
                dimFlags |= SceneFrameWriter.DIM_HAS_SKYLIGHT;
            }
            if (dim.skybox() == DimensionType.Skybox.OVERWORLD) {
                dimFlags |= SceneFrameWriter.DIM_OVERWORLD;
            } else if (dim.skybox() == DimensionType.Skybox.END) {
                dimFlags |= SceneFrameWriter.DIM_END;
            } else if (dim.hasCeiling()) {
                dimFlags |= SceneFrameWriter.DIM_NETHER;
            }
            rain = Math.clamp(level.getRainLevel(camera.cameraEntityPartialTicks), 0.0F, 1.0F);
            thunder = Math.clamp(level.getThunderLevel(camera.cameraEntityPartialTicks), 0.0F, 1.0F);
            var clock = dim.defaultClock();
            dayTime = clock
                          .map(holder -> {
                              var instance = level.clockManager().getInstance(holder);
                              return instance != null ? instance.totalTicks() : level.getLevelData().getGameTime();
                          })
                          .orElseGet(() -> level.getLevelData().getGameTime());
        }
        float celestial = 0.0F;
        if (sky != null && sky.skybox == DimensionType.Skybox.OVERWORLD) {
            celestial = sky.sunAngle;
            SUN_DIR[0] = (float)-Math.sin(sky.sunAngle);
            SUN_DIR[1] = (float)Math.cos(sky.sunAngle);
            SUN_DIR[2] = 0.0F;
            MOON_DIR[0] = (float)-Math.sin(sky.moonAngle);
            MOON_DIR[1] = (float)Math.cos(sky.moonAngle);
            MOON_DIR[2] = 0.0F;
        } else {
            SUN_DIR[0] = SUN_DIR[1] = SUN_DIR[2] = 0.0F;
            MOON_DIR[0] = MOON_DIR[1] = MOON_DIR[2] = 0.0F;
        }
        if (sky != null && sky.skyColor != null) {
            SKY_BASE_COLOR[0] = sky.skyColor.x();
            SKY_BASE_COLOR[1] = sky.skyColor.y();
            SKY_BASE_COLOR[2] = sky.skyColor.z();
        } else {
            SKY_BASE_COLOR[0] = FOG[0];
            SKY_BASE_COLOR[1] = FOG[1];
            SKY_BASE_COLOR[2] = FOG[2];
        }
        int medium = camera.fogType == FogType.WATER ? SceneFrameWriter.MEDIUM_WATER : camera.fogType == FogType.LAVA ? SceneFrameWriter.MEDIUM_LAVA : camera.fogType == FogType.POWDER_SNOW ? SceneFrameWriter.MEDIUM_POWDER_SNOW : SceneFrameWriter.MEDIUM_AIR;
        System.arraycopy(MATRICES, 0, UNJITTERED_PROJECTION, 0, 16);
        double dx = prevCamX - camera.pos.x;
        double dy = prevCamY - camera.pos.y;
        double dz = prevCamZ - camera.pos.z;
        boolean temporal = hasPrevTemporal && (dx * dx + dy * dy + dz * dz) < 1024.0;
        if (temporal) {
            PREV_CAM_DELTA[0] = (float)dx;
            PREV_CAM_DELTA[1] = (float)dy;
            PREV_CAM_DELTA[2] = (float)dz;
        } else {
            PREV_CAM_DELTA[0] = PREV_CAM_DELTA[1] = PREV_CAM_DELTA[2] = 0.0F;
            System.arraycopy(UNJITTERED_PROJECTION, 0, PREV_PROJECTION, 0, 16);
            System.arraycopy(MATRICES, 16, PREV_VIEW_ROTATION, 0, 16);
        }
        WRITER.environment(dimFlags, SUN_DIR, MOON_DIR, SKY_BASE_COLOR, celestial, dayTime, rain, thunder, medium, UNJITTERED_PROJECTION, PREV_PROJECTION, PREV_VIEW_ROTATION, PREV_CAM_DELTA, JITTER_NDC, temporal);
        System.arraycopy(UNJITTERED_PROJECTION, 0, PREV_PROJECTION, 0, 16);
        System.arraycopy(MATRICES, 16, PREV_VIEW_ROTATION, 0, 16);
        prevCamX = camera.pos.x;
        prevCamY = camera.pos.y;
        prevCamZ = camera.pos.z;
        hasPrevTemporal = true;
    }

    static void beginTerrainExtraction(TerrainSource source, LevelRenderer renderer, SceneFrameWriter.Atlases atlases, long lightmapId) {
        TerrainResidency.WORLD.begin(WRITER, ++frame, source.capacity(renderer), atlases, lightmapId);
        if (source.uploadPhase() == TerrainUploadPhase.PRE_WORLD) {
            SceneResources.terrainUpload(TerrainUploadPhase.PRE_WORLD);
        }
    }

    static void applyTerrainCapabilities(boolean available, ExtractionProfile profile, boolean terrainVertex, boolean terrainShader, boolean canTakeover, int prevLayers, boolean resident) {
        int flags;
        int takeover;
        if (!available) {
            flags = Capabilities.DRAW_PASSTHROUGH;
            takeover = Capabilities.L1_PER_DRAW;
        } else {
            flags = (profile.materials() ? Capabilities.EXACT_PRIMITIVE_MATERIAL : 0)
                | (profile.pureVoxelAo() ? Capabilities.PURE_VOXEL_AO : 0)
                | (terrainVertex ? Capabilities.VERTEX_POSITION_KNOWN : 0)
                | (terrainShader && canTakeover && prevLayers != 0 ? Capabilities.SHADER_REPLACEABLE : 0);
            if (resident) {
                flags |= Capabilities.RESIDENT_360_SCENE;
            }
            takeover = resident ? Capabilities.L3_EXCLUSIVE_RESIDENT : canTakeover && prevLayers != 0 ? Capabilities.L2_PREP_ELISION : Capabilities.L1_PER_DRAW;
        }
        capabilities = flags | WRITER.atlases().capabilities();
        WRITER.terrainCapabilities(flags, takeover);
    }

    static void enterWorld(CameraRenderState camera) {
        terrainLayers = 0;
        active = true;
        var terrainObserver = SceneTelemetry.terrainObserver();
        if (terrainObserver != null) {
            terrainObserver.managedMask(elidedTerrainLayers(), RenderSystem.tryGetDevice() instanceof LucioraGpuDevice);
        }
        DrawCapture.begin(WRITER, camera.viewRotationMatrix, INVERSE, worldProjection);
    }

    public static void extract(OptionsRenderState options, boolean wireframeTerrain, SkyRenderState sky) {
        if (pending == null) {
            return;
        }
        var observer = SceneTelemetry.frameObserver();
        if (observer != null) {
            observer.extracting();
        }
        var camera = pending;
        pending = null;
        var client = Minecraft.getInstance();
        var renderer = client.levelRenderer;
        var game = client.gameRenderer;
        var source = activeTerrain;
        SceneResources.beginTerrain();
        beginTerrainExtraction(source, renderer, PbrAtlases.descriptor(), SceneResources.id(game.lightmap().texture()));
        boolean improved = game.useImprovedTransparency();
        wireframe = wireframeTerrain;
        boolean mdi = renderer != null && renderer.isChunkRenderingUsingMultiDrawIndirect();
        boolean customLayout = customTerrainLayout();
        indirectTerrain = mdi;
        boolean canTakeover = source.available() && MANAGED && (mdi || customLayout) && (!wireframe || nativeWireframe()) && TerrainGate.allowWholeLayerTakeover();
        managedTerrainFrame = canTakeover;
        boolean observeFirst = !previousIndirect && !customLayout;
        ordered = canTakeover
            && !observeFirst
            && GpuWorldScene.current() != null
            && !improved
            && RenderSystem.tryGetDevice() instanceof LucioraGpuDevice backend
            && backend.nativeRenderer().worldTransparencyModel() == TransparencyModel.VANILLA_ORDERED
            && Pipelines.orderedTerrain(mdi, options.improvedFog, wireframe);
        view(camera, improved);
        source.extract(renderer, WRITER);
        SceneResources.GUARD.extracted();
        previousLayers = canTakeover && (previousIndirect || customLayout) ? terrainLayers : 0;
        previousIndirect = mdi;
        frameElidedLayers = canTakeover && (mdi || customLayout) ? (previousLayers | (ordered ? 4 : 0)) : 0;
        var profile = ExtractionProfile.current();
        boolean resident = source.available() && GpuWorldScene.current() != null;
        applyTerrainCapabilities(source.available(), profile, Pipelines.terrainVertex(), Pipelines.terrainShader(), canTakeover, previousLayers, resident);
        if (RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device) {
            device.phase(LucioraGpuDevice.Phase.WORLD);
            var main = game.mainRenderTarget();
            // Compute current-frame jitter before encoding the environment TLV chunk so jitter_ndc matches the projection matrix.
            device.canvas(main.getColorTexture(), main.getDepthTexture(), worldProjection, MATRICES, improved, JITTER_NDC);
            if (profile.environment()) {
                extractEnvironment(client, camera, sky);
            }
            if (MANAGED) {
                var blockView = client.getAtlasManager().getAtlasOrThrow(AtlasIds.BLOCKS).getTexture().textureView();
                int atlasBaseMip = blockView.baseMipLevel();
                int atlasMipCount = blockView.mipLevels();
                int atlasAnisotropy = Math.max(1, options.textureFiltering == TextureFilteringMethod.ANISOTROPIC ? options.maxAnisotropyValue : 1);
                // Vanilla LevelRenderer creates chunkLayerSampler with CLAMP_TO_EDGE + LINEAR + unbounded maxLod (1000.0f).
                int atlasSamplerFormat = 4 | 8 | 16;
                device.currentBatch().world(WRITER, SceneResources.TERRAIN_BUFFERS, SceneTelemetry.depthViews(), game.lightmap().texture(), main.getDepthTexture(), device.materialTable(), Util.getMillis(), Util.toMillis(options.chunkSectionFadeInTime), options.textureFiltering == TextureFilteringMethod.RGSS, ordered, wireframe, atlasSamplerFormat, Pipelines.extendedTerrainColors(), atlasBaseMip, atlasMipCount, 1000.0f, atlasAnisotropy);
            }
        } else {
            JITTER_NDC[0] = 0.0F;
            JITTER_NDC[1] = 0.0F;
            if (profile.environment()) {
                extractEnvironment(client, camera, sky);
            }
        }
        if (report) {
            report = false;
            LucioraDiagnostics.info(status());
        }
        enterWorld(camera);
        if (observer != null) {
            observer.extracted(WRITER.sections(), WRITER.faces(), SceneResources.heaps());
        }
    }
}
