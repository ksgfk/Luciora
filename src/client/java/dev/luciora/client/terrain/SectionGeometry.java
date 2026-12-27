package dev.luciora.client.terrain;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.client.SceneResources;
import dev.luciora.client.WorldScene;
import dev.luciora.client.world.Pipelines;

import java.nio.ByteBuffer;
import java.util.Arrays;

import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.CompiledSectionMesh;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSectionBufferSlice;

/**
 * The dispatcher lock protects extraction. The mesh monitor serializes allocation changes and close.
 */
public final class SectionGeometry {
    public record Layer(int bytes, int faces, int[] ranges, int format) {
        public Layer(int bytes, int faces, int[] ranges) {
            this(bytes, faces, ranges, SceneFrameWriter.FORMAT_VANILLA_PACKED);
        }
    }

    public record Resident(Layer layer, RenderSectionBufferSlice slice, long vertexId, long indexId, long indexBytes,
                           int indices) {
    }

    public interface Carrier {
        SectionGeometry luciora$geometry();
    }

    public interface Result extends Carrier {
        void luciora$setGeometry(SectionGeometry geometry);
    }

    private static final ChunkSectionLayer[] LAYERS = ChunkSectionLayer.values();
    private final float[] bounds = FaceBuckets.emptyBounds();
    private final int[] pendingFaces = new int[3];
    private final Layer[] layers = new Layer[3];
    private final Resident[] residents = new Resident[3];

    private volatile int sectionId;
    // Owned and mutated exclusively on the render thread by the active GpuWorldScene.
    GpuWorldScene.Entry entry;
    private long sectionEpoch;
    private boolean dirty;
    private boolean closed;
    private long syncedFadeStart;
    private int totalFaces;
    private Resident pendingIndex;
    private GpuBuffer solid;
    private GpuBuffer cutout;
    private GpuBuffer translucent;
    private GpuBuffer index;

    SectionGeometry() {
    }

    int totalFaces() {
        return totalFaces;
    }

    int drawableFaces() {
        return pendingIndex == null ? totalFaces : totalFaces - pendingIndex.layer().faces();
    }

    // Called under the dispatcher lock. Capture the ID once for both the delta and visibility.
    int cleanId(long fade) {
        int id = sectionId;
        return !dirty && syncedFadeStart == fade && sectionEpoch == TerrainResidency.WORLD.epoch() ? id : 0;
    }

    synchronized int synchronize(long fade) {
        if (closed || drawableFaces() == 0) {
            return 0;
        }
        var pool = TerrainResidency.WORLD;
        if (sectionEpoch != pool.epoch() || sectionId == 0) {
            sectionEpoch = pool.epoch();
            sectionId = pool.acquire();
        }
        syncedFadeStart = fade;
        dirty = false;
        return sectionId;
    }

    void seen(long frame) {
        if (solid != null) {
            SceneResources.seen(solid, frame);
        }
        if (cutout != null) {
            SceneResources.seen(cutout, frame);
        }
        if (translucent != null) {
            SceneResources.seen(translucent, frame);
        }
        if (index != null) {
            SceneResources.seen(index, frame);
        }
    }

    private void releaseSlot() {
        int id = sectionId;
        sectionId = 0;
        TerrainResidency.WORLD.release(sectionEpoch, id);
    }

    synchronized boolean closed() {
        return closed;
    }

    public synchronized void close() {
        GpuWorldScene.release(this);
        closed = true;
        releaseSlot();
        Arrays.fill(residents, null);
        pendingIndex = null;
        totalFaces = 0;
        solid = null;
        cutout = null;
        translucent = null;
        index = null;
    }

    public float[] bounds() {
        return bounds;
    }

    public Resident resident(ChunkSectionLayer layer) {
        var resident = residents[layer.ordinal()];
        return resident == pendingIndex ? null : resident;
    }

    private static boolean canReorderInPlace() {
        return WorldScene.MANAGED && TerrainGate.allowWholeLayerTakeover() && Pipelines.terrainShader();
    }

    public static SectionGeometry compile(SectionCompiler.Results results) {
        boolean reorder = canReorderInPlace();
        SectionGeometry geometry = new SectionGeometry();
        results.renderedLayers.forEach((layer, mesh) -> {
            ByteBuffer data = mesh.vertexBuffer();
            int faces = mesh.drawState().vertexCount() / 4;
            geometry.pendingFaces[layer.ordinal()] = faces;
            geometry.layers[layer.ordinal()] = new Layer(data.remaining(), faces, FaceBuckets.analyze(data, faces, reorder && layer != ChunkSectionLayer.TRANSLUCENT, geometry.bounds));
        });
        return geometry;
    }

    public static SectionGeometry deferred(SectionCompiler.Results results) {
        SectionGeometry geometry = new SectionGeometry();
        results.renderedLayers.forEach((layer, mesh) -> geometry.pendingFaces[layer.ordinal()] = mesh.drawState().vertexCount() / 4);
        return geometry;
    }

    int pendingFaces(ChunkSectionLayer layer) {
        return pendingFaces[layer.ordinal()];
    }

    synchronized void recordPacked(ChunkSectionLayer layer, int bytes, int faces, int[] ranges, int format, float[] layerBounds) {
        for (int axis = 0; axis < 3; ++axis) {
            bounds[axis] = Math.min(bounds[axis], layerBounds[axis]);
            bounds[axis + 3] = Math.max(bounds[axis + 3], layerBounds[axis + 3]);
        }
        layers[layer.ordinal()] = new Layer(bytes, faces, ranges, format);
    }

    public static void ensureAnalyzed(CompiledSectionMesh mesh, ChunkSectionLayer layer, ByteBuffer vertices) {
        var geometry = ((Carrier) mesh).luciora$geometry();
        if (geometry == null) {
            return;
        }
        int ordinal = layer.ordinal();
        synchronized (geometry) {
            if (geometry.layers[ordinal] != null) {
                return;
            }
            int faces = geometry.pendingFaces[ordinal];
            if (faces <= 0) {
                return;
            }
            geometry.layers[ordinal] = new Layer(vertices.remaining(), faces, FaceBuckets.analyze(vertices, faces, canReorderInPlace() && layer != ChunkSectionLayer.TRANSLUCENT, geometry.bounds));
        }
    }

    /**
     * Either upload can finish first. A resort may replace only the index allocation.
     */
    public static void uploaded(SectionRenderDispatcher dispatcher, CompiledSectionMesh mesh, ChunkSectionLayer layer) {
        if (GpuWorldScene.current() == null) {
            uploaded(mesh, layer, dispatcher.getRenderSectionSlice(mesh, layer));
        }
    }

    static void uploaded(CompiledSectionMesh mesh, ChunkSectionLayer layer, RenderSectionBufferSlice slice) {
        var geometry = ((Carrier) mesh).luciora$geometry();
        var draw = mesh.getSectionDraw(layer);
        if (geometry == null || draw == null || slice == null || draw.hasCustomIndexBuffer() && slice.indexBuffer() == null) {
            return;
        }
        long indexId = draw.hasCustomIndexBuffer() ? SceneResources.id(slice.indexBuffer()) : 0;
        long indexBytes = draw.hasCustomIndexBuffer() ? (long) draw.indexCount() * draw.indexType().bytes : 0;
        geometry.uploaded(layer, new Resident(geometry.layers[layer.ordinal()], slice, SceneResources.id(slice.vertexBuffer()), indexId, indexBytes, draw.indexCount()));
    }

    synchronized void uploaded(ChunkSectionLayer layer, Resident resident) {
        if (closed) {
            return;
        }
        int i = layer.ordinal();
        if (residents[i] == null) {
            totalFaces += resident.layer().faces();
        }
        residents[i] = resident;
        dirty = true;
        cache(layer, resident);
    }

    private void cache(ChunkSectionLayer layer, Resident resident) {
        var vertex = resident == null ? null : resident.slice().vertexBuffer();
        switch (layer) {
            case SOLID -> solid = vertex;
            case CUTOUT -> cutout = vertex;
            case TRANSLUCENT -> {
                translucent = vertex;
                index = resident == null || resident.indexId() == 0 ? null : resident.slice().indexBuffer();
                pendingIndex = null;
            }
        }
    }

    public synchronized void freed(GpuBuffer heap, long offset) {
        for (var layer : LAYERS) {
            int i = layer.ordinal();
            var resident = residents[i];
            if (resident == null) {
                continue;
            }
            var slice = resident.slice();
            if (slice.vertexBuffer() == heap && slice.vertexBufferOffset() == offset) {
                dirty = true;
                totalFaces -= resident.layer().faces();
                residents[i] = null;
                cache(layer, null);
                if (totalFaces == 0) {
                    releaseSlot();
                }
            } else if (resident.indexId() != 0 && slice.indexBuffer() == heap && slice.indexBufferOffset() == offset) {
                // A resort frees the old index first. Keep the vertex lease but never export a freed range.
                dirty = true;
                pendingIndex = resident;
                translucent = null;
                index = null;
            }
        }
    }
}
