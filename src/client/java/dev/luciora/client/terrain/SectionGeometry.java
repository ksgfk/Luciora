package dev.luciora.client.terrain;

import java.nio.ByteBuffer;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import dev.luciora.client.SceneResources;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.CompiledSectionMesh;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSectionBufferSlice;

/** Metadata follows the mesh identity through asynchronous uploads. Residency uses the dispatcher lock. */
public final class SectionGeometry {
    public record Layer(int bytes, int faces, int[] ranges) {
    }

    public record Resident(Layer layer, RenderSectionBufferSlice slice, long vertexId, long indexId,
                           long indexBytes, int indices) {
    }

    public interface Carrier {
        SectionGeometry luciora$geometry();
    }

    public interface Result extends Carrier {
        void luciora$setGeometry(SectionGeometry geometry);
    }

    private final float[] bounds = FaceBuckets.emptyBounds();
    private final Layer[] layers = new Layer[3];
    private final Resident[] residents = new Resident[3];

    private SectionGeometry() {
    }

    public float[] bounds() {
        return bounds;
    }

    public Resident resident(ChunkSectionLayer layer) {
        return residents[layer.ordinal()];
    }

    public static SectionGeometry compile(SectionCompiler.Results results) {
        SectionGeometry geometry = new SectionGeometry();
        results.renderedLayers.forEach((layer, mesh) -> {
            ByteBuffer data = mesh.vertexBuffer();
            int faces = mesh.drawState().vertexCount() / 4;
            geometry.layers[layer.ordinal()] = new Layer(data.remaining(), faces,
                    FaceBuckets.analyze(data, faces, layer == ChunkSectionLayer.SOLID, geometry.bounds));
        });
        return geometry;
    }

    /** Either upload can finish first. A resort may replace only the index allocation. */
    public static void uploaded(SectionRenderDispatcher dispatcher, CompiledSectionMesh mesh, ChunkSectionLayer layer) {
        var geometry = ((Carrier) mesh).luciora$geometry();
        var draw = mesh.getSectionDraw(layer);
        var slice = dispatcher.getRenderSectionSlice(mesh, layer);
        if (geometry == null || draw == null || slice == null || draw.hasCustomIndexBuffer() && slice.indexBuffer() == null) {
            return;
        }
        long indexId = draw.hasCustomIndexBuffer() ? SceneResources.id(slice.indexBuffer()) : 0;
        long indexBytes = draw.hasCustomIndexBuffer() ? (long) draw.indexCount() * draw.indexType().bytes : 0;
        geometry.residents[layer.ordinal()] = new Resident(geometry.layers[layer.ordinal()], slice,
                SceneResources.id(slice.vertexBuffer()), indexId, indexBytes, draw.indexCount());
    }

    public void freed(GpuBuffer heap, long offset) {
        for (int i = 0; i < residents.length; i++) {
            if (residents[i] != null) {
                var slice = residents[i].slice();
                if ((slice.vertexBuffer() == heap && slice.vertexBufferOffset() == offset)
                        || (slice.indexBuffer() == heap && slice.indexBufferOffset() == offset)) {
                    residents[i] = null;
                }
            }
        }
    }
}
