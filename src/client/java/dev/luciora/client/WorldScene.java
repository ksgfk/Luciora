package dev.luciora.client;

import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.client.material.PbrAtlases;
import dev.luciora.client.mixin.terrain.RenderSectionAccessor;
import dev.luciora.client.terrain.SectionGeometry;
import dev.luciora.client.world.DrawCapture;
import dev.luciora.client.world.ModelCapture;
import dev.luciora.diagnostics.LucioraDiagnostics;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import org.joml.Matrix4f;

public final class WorldScene {
    static final SceneFrameWriter WRITER = new SceneFrameWriter();
    private static final ChunkSectionLayer[] LAYERS = ChunkSectionLayer.values();
    private static final Matrix4f INVERSE = new Matrix4f();
    private static final float[] MATRICES = new float[48];
    private static final float[] FOG = new float[8];
    private static GpuBufferSlice worldProjection;
    private static boolean active;
    private static boolean ready;
    private static int warmup;
    private static long frame;
    private static long epoch = 1;

    private WorldScene() {
    }

    public static void reset() {
        epoch++;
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
        SceneResources.GUARD.begin();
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
            WRITER.worldExtracted();
            if (SceneResources.GUARD.end()) {
                SceneResources.submit();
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

    /** Called within vanilla's dispatcher lock, after repositioning and before either draw path. */
    public static void extract(LevelRenderer renderer, CameraRenderState camera, boolean improved, long lightmap) {
        var visible = renderer.visibleSections();
        WRITER.begin(++frame, epoch, visible.size(), PbrAtlases.descriptor(), lightmap);
        view(camera, improved);
        for (int i = 0; i < visible.size(); i++) {
            var section = visible.get(i);
            var mesh = section.getSectionMesh();
            if (!(mesh instanceof SectionGeometry.Carrier carrier) || carrier.luciora$geometry() == null) {
                continue;
            }
            SectionGeometry geometry = carrier.luciora$geometry();
            boolean started = false;
            for (var layer : LAYERS) {
                var resident = geometry.resident(layer);
                if (resident == null) {
                    continue;
                }
                var info = resident.layer();
                var slice = resident.slice();
                if (!started) {
                    var origin = section.getRenderOrigin();
                    WRITER.section(origin.getX(), origin.getY(), origin.getZ(),
                            ((RenderSectionAccessor) section).luciora$uploadedTime(), geometry.bounds());
                    started = true;
                }
                if (resident.indexId() != 0) {
                    SceneResources.GUARD.reference(slice.indexBuffer(), slice.indexBufferOffset(), resident.indexBytes());
                }
                SceneResources.GUARD.reference(slice.vertexBuffer(), slice.vertexBufferOffset(), info.bytes());
                WRITER.layer(layer.ordinal(), resident.vertexId(), slice.vertexBufferOffset(), info.bytes(),
                        resident.indexId(), slice.indexBufferOffset(), resident.indexBytes(), info.faces(), resident.indices(), info.ranges());
            }
        }
        SceneResources.GUARD.extracted();
        active = true;
        DrawCapture.begin(WRITER, camera.viewRotationMatrix, INVERSE, worldProjection);
    }
}
