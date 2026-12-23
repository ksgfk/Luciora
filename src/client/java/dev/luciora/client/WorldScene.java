package dev.luciora.client;

import dev.luciora.client.config.LucioraConfig;
import java.lang.foreign.MemorySegment;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.pipeline.ShaderSource;
import dev.luciora.client.world.Pipelines;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import dev.luciora.client.renderpearl.CommandTape;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.rhi.NativeRenderer.TransparencyModel;
import dev.luciora.bridge.Capabilities;
import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.client.terrain.TerrainGate;
import dev.luciora.client.terrain.GpuWorldScene;
import dev.luciora.bridge.SceneFrameWriter.TerrainUploadPhase;
import dev.luciora.client.material.PbrAtlases;
import dev.luciora.client.terrain.TerrainResidency;
import dev.luciora.client.terrain.TerrainSource;
import dev.luciora.client.world.DrawCapture;
import dev.luciora.client.world.DrawPolicy;
import dev.luciora.client.world.ModelCapture;
import dev.luciora.diagnostics.LucioraDiagnostics;
import dev.luciora.diagnostics.SceneTelemetry;
import net.minecraft.client.Minecraft;
import net.minecraft.client.TextureFilteringMethod;
import net.minecraft.client.renderer.state.OptionsRenderState;
import net.minecraft.util.Util;
import net.minecraft.client.renderer.state.level.CameraRenderState;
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
                packed.put((byte) (Math.clamp(vertices[i + axis], -1.0F, 1.0F) * 127.0F));
            }
            packed.put((byte) 0);
        }
        device.nativeRenderer().upsertModelMesh(id + 16, packed.array(), 4 * quads, 6 * quads);
        meshIndices[id] = 6 * quads;
    }

    public static int drawDomain() {
        return DrawCapture.domain();
    }

    static final SceneFrameWriter WRITER = new SceneFrameWriter();
    private static final TerrainSource TERRAIN = TerrainSource.current();
    private static final Matrix4f INVERSE = new Matrix4f();
    private static final float[] MATRICES = new float[48];
    private static final float[] FOG = new float[8];
    private static CameraRenderState pending;
    private static GpuBufferSlice worldProjection;
    private static boolean active;
    private static int terrainLayers;
    private static int previousLayers;
    private static boolean ordered;
    private static boolean wireframe;
    private static int capabilities;
    private static boolean report = true;

    public static boolean usesPackedTerrain() {
        return !TerrainGate.external();
    }

    public static boolean supportsZeroBaseTerrain(RenderPipeline pipeline, ShaderSource source) {
        return usesPackedTerrain() && Pipelines.supportsZeroBaseTerrain(pipeline, source);
    }

    public static boolean trusted(RenderPipeline pipeline, ShaderSource source) {
        return Pipelines.trusted(pipeline, source);
    }

    public static boolean managedTerrain() {
        return active && MANAGED && !wireframe && !TerrainGate.external() && DrawCapture.terrain();
    }

    public static void reload() {
        terrainLayers = previousLayers = 0;
        ordered = false;
        report = true;
    }

    private static String canvas = "LDR passthrough";
    private static boolean linearFrame;

    public static void canvasMode(boolean linear) {
        linearFrame = false;
        canvas = linear ? "0B observation" : "LDR passthrough";
    }

    public static boolean linearFrame() {
        return linearFrame;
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

    public static void canvas(String reason, int matched) {
        String value = reason == null ? "0A linear projectionMatches=" + matched : "0B LDR " + reason;
        if (!value.equals(canvas) && (canvas.equals("0B observation") || canvas.startsWith("0A") != value.startsWith("0A"))) {
            LucioraDiagnostics.info("World canvas " + value);
        }
        canvas = value;
        linearFrame = reason == null;
    }

    private static String domain(int id) {
        return "0x" + Integer.toHexString(WRITER.draws().capabilities(id));
    }

    public static String status() {
        int level = GpuWorldScene.current() != null ? 3 : MANAGED && TerrainGate.allowElision() && previousLayers != 0 ? 2 : 1;
        return "backend=" + LucioraConfig.current().backend() + " pipeline=" + pipeline() + " terrain=" + TERRAIN.getClass().getSimpleName()
                + " L" + level + " capabilities=0x" + Integer.toHexString(capabilities)
                + " lit=" + domain(DrawPolicy.LIT) + " vfx=" + domain(DrawPolicy.VFX)
                + " ui=" + domain(DrawPolicy.UI) + " hand=" + domain(DrawPolicy.VIEW_MODEL)
                + " " + LucioraGpuDevice.registrationStats() + " canvas=" + canvas + " " + ModelCapture.bakeStats() + " veto=" + TerrainGate.evidence();
    }

    public static void terrainLayer(int layer) {
        if (active && (layer == 1 || layer == 2)) {
            terrainLayers |= 1 << (layer - 1);
        }
    }

    public static boolean orderedTerrain() {
        return ordered;
    }

    public static int elidedTerrainLayers() {
        return active && MANAGED && !wireframe && TerrainGate.allowElision() ? previousLayers | (ordered ? 4 : 0) : 0;
    }

    private static boolean ready;
    private static int warmup;
    private static long frame;

    private WorldScene() {
    }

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
        SceneResources.GUARD.begin(TERRAIN.uploadPhase());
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
        }
    }

    private static float fraction(double coordinate, int block) {
        return Math.min((float) (coordinate - block), Math.nextDown(1.0F));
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
        int x = (int) Math.floor(camera.pos.x);
        int y = (int) Math.floor(camera.pos.y);
        int z = (int) Math.floor(camera.pos.z);
        ModelCapture.camera(x, y, z, camera.pos.x - x, camera.pos.y - y, camera.pos.z - z);
        WRITER.view(MATRICES, x, y, z, fraction(camera.pos.x, x), fraction(camera.pos.y, y),
                fraction(camera.pos.z, z), FOG, camera.cameraEntityPartialTicks, improved);
    }

    public static void extract(OptionsRenderState options, boolean wireframeTerrain) {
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
        SceneResources.beginTerrain();
        TerrainResidency.WORLD.begin(WRITER, ++frame, TERRAIN.capacity(renderer), PbrAtlases.descriptor(), SceneResources.id(game.lightmap().texture()));
        if (TERRAIN.uploadPhase() == TerrainUploadPhase.PRE_WORLD) {
            SceneResources.terrainUpload(TerrainUploadPhase.PRE_WORLD);
        }
        boolean improved = game.useImprovedTransparency();
        wireframe = wireframeTerrain;
        ordered = MANAGED && GpuWorldScene.current() != null && TerrainGate.allowElision()
                && !improved && !wireframe && RenderSystem.tryGetDevice() instanceof LucioraGpuDevice backend
                && backend.nativeRenderer().worldTransparencyModel() == TransparencyModel.VANILLA_ORDERED
                && Pipelines.orderedTerrain(options.improvedFog) && TerrainGate.allowElision();
        view(camera, improved);
        TERRAIN.extract(renderer, WRITER);
        SceneResources.GUARD.extracted();
        previousLayers = TerrainGate.allowElision() ? terrainLayers : 0;
        int flags = TerrainGate.external() ? Capabilities.DRAW_PASSTHROUGH
                : Capabilities.EXACT_PRIMITIVE_MATERIAL | Capabilities.PURE_VOXEL_AO
                | (Pipelines.terrainVertex() ? Capabilities.VERTEX_POSITION_KNOWN : 0)
                | (Pipelines.terrainShader() && previousLayers != 0 ? Capabilities.SHADER_REPLACEABLE : 0);
        if (GpuWorldScene.current() != null) {
            flags |= Capabilities.RESIDENT_360_SCENE;
        }
        capabilities = flags | WRITER.atlases().capabilities();
        WRITER.terrainCapabilities(flags, GpuWorldScene.current() != null ? Capabilities.L3_EXCLUSIVE_RESIDENT
                : MANAGED && previousLayers != 0 ? Capabilities.L2_PREP_ELISION : Capabilities.L1_PER_DRAW);
        if (RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device) {
            device.phase(LucioraGpuDevice.Phase.WORLD);
            var main = game.mainRenderTarget();
            device.canvas(main.getColorTexture(), main.getDepthTexture(), worldProjection, MATRICES, game.useImprovedTransparency());
            if (MANAGED) {
                device.currentBatch().world(WRITER, SceneResources.TERRAIN_BUFFERS, SceneTelemetry.depthViews(),
                        game.lightmap().texture(), device.materialTable(), Util.getMillis(), Util.toMillis(options.chunkSectionFadeInTime),
                        options.textureFiltering == TextureFilteringMethod.RGSS, ordered);
            }
        }
        if (report) {
            report = false;
            LucioraDiagnostics.info(status());
        }
        terrainLayers = 0;
        active = true;
        DrawCapture.begin(WRITER, camera.viewRotationMatrix, INVERSE, worldProjection);
        if (observer != null) {
            observer.extracted(WRITER.sections(), WRITER.faces(), SceneResources.heaps());
        }
    }
}
