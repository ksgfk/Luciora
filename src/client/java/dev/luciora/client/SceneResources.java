package dev.luciora.client;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.pipeline.DepthStencilState;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import dev.luciora.bridge.NativeBindings;
import dev.luciora.bridge.NativePlatform;
import dev.luciora.bridge.NativeSceneSink;
import dev.luciora.bridge.SceneFrameWriter.TerrainUploadPhase;
import dev.luciora.client.config.LucioraConfig;
import dev.luciora.client.terrain.TerrainResidency;
import dev.luciora.client.terrain.WorldGuard;
import dev.luciora.client.world.DrawCapture;
import dev.luciora.client.world.ModelCapture;
import dev.luciora.client.world.Pipelines;
import dev.luciora.diagnostics.LucioraDiagnostics;
import dev.luciora.diagnostics.SceneTelemetry;
import dev.luciora.diagnostics.SurfaceMaterial;

import java.io.IOException;
import java.util.ArrayList;
import java.util.IdentityHashMap;
import java.util.List;

import net.fabricmc.loader.api.FabricLoader;

/**
 * Identity only. Never substitute a buffer, texture or device passed to the backend.
 */
public final class SceneResources {
    public static final boolean VERIFY = SceneTelemetry.VERIFY;
    public static final WorldGuard GUARD = new WorldGuard(message -> LucioraDiagnostics.warn(message, new IllegalStateException(message)));
    private static final IdentityHashMap<Object, Long> IDS = new IdentityHashMap<>();
    private static final ArrayList<GpuBuffer> TRANSIENT = new ArrayList<>();

    public interface Sampler {
        long luciora$samplerId();
    }

    private static long nextSampler;

    public static synchronized long nextSamplerId() {
        return ++nextSampler;
    }

    public static void compiled(FrontendRenderPipeline pipeline, DepthStencilState depth) {
        Pipelines.compiled(pipeline, depth);
    }

    public static void recordWrite(GpuBuffer buffer, long offset, long size) {
        GUARD.write(buffer, offset, size);
    }

    public interface Tracked {
        long luciora$id();

        void luciora$id(long id);

        long luciora$seenFrame();

        void luciora$seenFrame(long frame);
    }

    static final ArrayList<GpuBuffer> TERRAIN_BUFFERS = new ArrayList<>();
    private static int heaps;
    private static long sequence;
    private static NativeBindings bindings;
    private static NativeSceneSink sink;
    private static boolean initialized;

    private SceneResources() {
    }

    public static boolean sceneSinkRequired() {
        return VERIFY || LucioraConfig.current().backend().equals("mojang");
    }

    public static synchronized void start() {
        if (initialized) {
            return;
        }
        initialized = true;
        if (!sceneSinkRequired()) {
            SceneTelemetry.sceneSinkActive(false);
            LucioraDiagnostics.info("Release RHI mode: native scene sidecar validation disabled");
            return;
        }
        try {
            bindings = NativeBindings.load(NativePlatform.current(), FabricLoader.getInstance().getGameDir()).orElse(null);
            if (bindings == null) {
                SceneTelemetry.sceneSinkActive(false);
                LucioraDiagnostics.info("Java scene extraction enabled");
                return;
            }
            sink = bindings.createSceneSink();
            SceneTelemetry.sceneSinkActive(true);
            LucioraDiagnostics.info("Native scene validation enabled");
        } catch (IOException | RuntimeException | LinkageError failure) {
            SceneTelemetry.sceneSinkActive(false);
            LucioraDiagnostics.warn("Native scene validation unavailable. Continuing in Java.", failure);
        }
    }

    public static synchronized void created(Object resource, boolean transientBuffer) {
        start();
        long id = ++sequence;
        boolean trackedResource = resource instanceof Tracked;
        if (trackedResource) {
            ((Tracked) resource).luciora$id(id);
        } else {
            IDS.put(resource, id);
        }
        if (transientBuffer && (sink != null || VERIFY || !trackedResource)) {
            TRANSIENT.add((GpuBuffer) resource);
        }
        if (sink != null) {
            if (resource instanceof GpuBuffer buffer) {
                sink.registerBuffer(id, buffer.size());
            } else {
                sink.registerTexture(id);
            }
        }
    }

    static void beginTerrain() {
        TERRAIN_BUFFERS.clear();
        heaps = 0;
    }

    static int heaps() {
        return heaps;
    }

    public static void seen(GpuBuffer buffer, long frame) {
        var tracked = (Tracked) buffer;
        if (tracked.luciora$seenFrame() != frame) {
            tracked.luciora$seenFrame(frame);
            heaps++;
            if (WorldScene.MANAGED && !TERRAIN_BUFFERS.contains(buffer)) {
                TERRAIN_BUFFERS.add(buffer);
            }
        }
    }

    /**
     * Exposes an offscreen resident L3 terrain page in the native ResourceTable without
     * altering the main-view visible heap count tracked against SceneSink.
     */
    public static void residentBuffer(GpuBuffer buffer) {
        if (WorldScene.MANAGED && buffer != null && !TERRAIN_BUFFERS.contains(buffer)) {
            TERRAIN_BUFFERS.add(buffer);
        }
    }

    public static long id(Object resource) {
        if (resource instanceof Tracked tracked) {
            long id = tracked.luciora$id();
            if (id == 0) {
                throw new IllegalStateException("Closed scene resource");
            }
            return id;
        }
        return fallbackId(resource);
    }

    private static synchronized long fallbackId(Object resource) {
        Long id = IDS.get(resource);
        if (id == null) {
            throw new IllegalStateException("Unregistered scene resource " + resource);
        }
        return id;
    }

    public static synchronized void closed(Object resource) {
        long id;
        if (resource instanceof Tracked tracked) {
            id = tracked.luciora$id();
            tracked.luciora$id(0);
        } else {
            Long stored = IDS.remove(resource);
            id = stored == null ? 0 : stored;
        }
        if (id != 0) {
            if (VERIFY) {
                GUARD.released(resource);
            }
            if (sink != null) {
                sink.unregister(id);
            }
        }
    }

    // Transient slices can expire on submit without an explicit close().
    public static synchronized void retireTransient() {
        TRANSIENT.removeIf(buffer -> {
            if (!buffer.isClosed()) {
                return false;
            }
            closed(buffer);
            return true;
        });
    }

    public static void terrainUpload(TerrainUploadPhase phase) {
        if (GUARD.upload(phase)) {
            WorldScene.WRITER.terrainUpload(phase);
        }
    }

    public static synchronized void setMaterialTable(List<SurfaceMaterial> table) {
        if (sink != null) {
            sink.setMaterialTable(table);
        }
    }

    public static synchronized void upsertRigidMesh(int id, int quads, float[] bounds, float[] vertices) {
        WorldScene.mesh(id, quads, vertices);
        if (sink != null) {
            sink.upsertRigidMesh(id, quads, bounds, vertices);
        }
    }

    public static synchronized void removeRigidMesh(int id) {
        WorldScene.mesh(id, 0, null);
        if (sink != null) {
            sink.removeRigidMesh(id);
        }
    }

    static synchronized void submit() {
        if (sink != null) {
            try {
                sink.submit(WorldScene.WRITER);
            } catch (IllegalStateException invalid) {
                TerrainResidency.WORLD.reset();
                LucioraDiagnostics.warn("Scene rejected", invalid);
            }
            var observer = SceneTelemetry.geometryObserver();
            if (observer != null) {
                observer.accept(WorldScene.WRITER.draws().geometry());
            }
            var stats = sink.stats();
            var draws = stats.draws();
            var atlases = WorldScene.WRITER.atlases();
            SceneTelemetry.publish(new SceneTelemetry(stats.frame(), stats.epoch(), stats.accepted(), stats.errors() + GUARD.errors(), stats.heaps(), stats.sections(), stats.compact(), stats.translucent(), stats.faces(), stats.solid(), stats.culled(), draws.lit(), draws.vfx(), draws.ui(), draws.viewModel(), draws.gui(), draws.semantic(), draws.opaque(), draws.projectionMatches(), draws.inlineGlint(), draws.oit(), DrawCapture.stageOne(), DrawCapture.skipped(), DrawCapture.extraLit(), DrawCapture.extraHand(), stats.quads().rigid(), stats.quads().particles(), stats.quads().fallback(), stats.materialCount(), stats.taggedSemanticDraws(), stats.taggedRigidInstances(), stats.pbrAtlasFlags(), atlases.normal(), atlases.specular(), stats.residentSections()));
        }
    }

    public static synchronized void stop() {
        ModelCapture.reload();
        WorldScene.WRITER.close();
        IDS.clear();
        TRANSIENT.clear();
        if (sink != null) {
            sink.close();
            sink = null;
        }
        SceneTelemetry.sceneSinkActive(false);
        if (bindings != null) {
            try {
                bindings.close();
            } catch (IOException failure) {
                LucioraDiagnostics.warn("Native cleanup failed", failure);
            }
        }
    }
}
