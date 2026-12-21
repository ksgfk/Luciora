package dev.luciora.client;

import java.lang.foreign.MemorySegment;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.bridge.SceneFrameWriter.TerrainUploadPhase;
import dev.luciora.client.material.PbrAtlases;
import dev.luciora.client.terrain.TerrainResidency;
import dev.luciora.client.terrain.TerrainSource;
import dev.luciora.client.world.DrawCapture;
import dev.luciora.client.world.ModelCapture;
import dev.luciora.diagnostics.LucioraDiagnostics;
import dev.luciora.diagnostics.SceneTelemetry;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import org.joml.Matrix4f;

public final class WorldScene {
    public static final boolean MANAGED = Boolean.getBoolean("luciora.world.managed");
    private static int[] meshIndices = new int[256];

    public static int meshIndices(int mesh) {
        return mesh > 0 && mesh < meshIndices.length ? meshIndices[mesh] : 0;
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

    public static void terrainLayer(int layer) {
        if (active && layer != 0) {
            terrainLayers |= 1 << (layer - 1);
        }
    }

    /** Only elide duplicate vanilla draws after seeing a supported pipeline in the preceding world. */
    public static int previousTerrainLayers() {
        return active && MANAGED ? previousLayers : 0;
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
        terrainLayers = previousLayers = 0;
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

    public static void extract() {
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
        view(camera, game.useImprovedTransparency());
        TERRAIN.extract(renderer, WRITER);
        SceneResources.GUARD.extracted();
        if (RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device) {
            device.phase(LucioraGpuDevice.Phase.WORLD);
            if (MANAGED) {
                device.currentBatch().world(WRITER, SceneResources.TERRAIN_BUFFERS, SceneTelemetry.depthViews());
            }
        }
        previousLayers = terrainLayers;
        terrainLayers = 0;
        active = true;
        DrawCapture.begin(WRITER, camera.viewRotationMatrix, INVERSE, worldProjection);
        if (observer != null) {
            observer.extracted(WRITER.sections(), WRITER.faces(), SceneResources.heaps(), SceneResources.tagPages());
        }
    }
}
