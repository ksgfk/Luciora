package dev.luciora.client.world;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import com.mojang.renderpearl.util.TextureViewAndSampler;
import dev.luciora.bridge.DrawWriter;
import dev.luciora.bridge.DrawWriter.Command;
import dev.luciora.bridge.DrawWriter.Slice;
import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.client.SceneResources;
import dev.luciora.client.terrain.TerrainGate;

import java.lang.foreign.MemorySegment;
import java.util.Arrays;
import java.util.Map;

import net.minecraft.client.renderer.RenderPassLayouts;
import org.joml.Matrix4fc;

/**
 * Only the render thread observes draws. The frontend owns all bound objects.
 */
public final class DrawCapture {
    private static final DrawPolicy POLICY = new DrawPolicy();
    private static final int[] DEFAULT_RECTANGLES = new int[8];
    private static final float[] TRANSFORM = new float[36];
    // The writer consumes every field synchronously. Vertex and index slices may be live together.
    private static final Slice VERTEX = new Slice(0, 0, 0);
    private static final Slice INDEX = new Slice(0, 0, 0);
    private static final Slice RESOURCE = new Slice(0, 0, 0);
    private static final Command COMMAND = new Command(false, 0, 0, 0, 0, 0, 0);
    private static final DrawWriter.Surface SURFACE = new DrawWriter.Surface(0, null, 0, 0, 0, 0, null, 0);
    private static RenderSystem.AutoStorageIndexBuffer[] patterns = new RenderSystem.AutoStorageIndexBuffer[32];
    private static long[] sequential = new long[32];
    private static int pending;
    private static Matrix4fc rotation;
    private static Matrix4fc inverse;
    private static GpuBufferSlice projection;
    private static GpuBufferSlice hud;
    private static DrawWriter writer;
    private static float glintAlpha;
    private static int extraLit;
    private static int extraHand;
    private static int skipped;
    private static int stageOne;
    private static int terrainPassGeneration;

    private DrawCapture() {
    }

    public static void begin(SceneFrameWriter frame, Matrix4fc viewRotation, Matrix4fc rotationInverse, GpuBufferSlice worldProjection) {
        rotation = viewRotation;
        inverse = rotationInverse;
        writer = frame.draws();
        projection = worldProjection;
        extraLit = 0;
        extraHand = 0;
        skipped = 0;
        stageOne = 0;
        terrainPassGeneration = 0;
        frame.worldProjection(slice(projection));
        push(DrawPolicy.Scope.WORLD);
    }

    public static void hand(GpuBufferSlice buffer) {
        hud = buffer;
        push(DrawPolicy.Scope.HAND);
    }

    public static void push(DrawPolicy.Scope scope) {
        if (writer != null) {
            if (scope == DrawPolicy.Scope.TERRAIN) {
                terrainPassGeneration++;
            }
            POLICY.push(scope);
        }
    }

    public static int terrainPassGeneration() {
        return terrainPassGeneration;
    }

    public static void pop() {
        if (writer != null) {
            POLICY.pop();
        }
    }

    private static RenderSystem.AutoStorageIndexBuffer pattern(GpuBuffer buffer) {
        var quad = RenderSystem.getSequentialBuffer(PrimitiveTopology.QUADS);
        var lines = RenderSystem.getSequentialBuffer(PrimitiveTopology.LINES);
        var plain = RenderSystem.getSequentialBuffer(PrimitiveTopology.TRIANGLES);
        return buffer == quad.getBuffer() ? quad : buffer == lines.getBuffer() ? lines : buffer == plain.getBuffer() ? plain : null;
    }

    public static void end() {
        pop();
        // prepareTranslucents may replace a shared IB after earlier passes. Its index pattern is immutable.
        while (pending != 0) {
            var pattern = patterns[--pending];
            var buffer = pattern.getBuffer();
            writer.resolveIndex(sequential[pending], slice(INDEX, buffer, 0, buffer.size()), pattern.type().bytes);
            patterns[pending] = null;
        }
        singlePacket = false;
        opaque = -1;
        semanticDraw = false;
        terrainPassGeneration = 0;
        writer = null;
        projection = null;
        hud = null;
        Transforms.clear();
    }

    public static void glintAlpha(float alpha) {
        glintAlpha = alpha;
    }

    public static int extraLit() {
        return extraLit;
    }

    public static int extraHand() {
        return extraHand;
    }

    public static int skipped() {
        return skipped;
    }

    public static int stageOne() {
        return stageOne;
    }

    private static int stage(RenderPassLayout.Subpass pass) {
        if (pass == RenderPassLayouts.OIT_DEPTH_BOUNDS_SUBPASS) {
            return 1;
        }
        if (pass == RenderPassLayouts.OIT_TRANSMITTANCE_SUBPASS) {
            return 2;
        }
        return pass == RenderPassLayouts.OIT_ACCUMULATE_SUBPASS ? 3 : 0;
    }

    private static boolean matches(GpuBufferSlice a, GpuBufferSlice b) {
        return a != null && b != null && a.buffer() == b.buffer() && a.offset() == b.offset() && a.length() == b.length();
    }

    private static Slice slice(GpuBufferSlice value) {
        if (value == null) {
            return Slice.EMPTY;
        }
        return slice(RESOURCE, value.buffer(), value.offset(), value.length());
    }

    // TransientGpuBuffer supports references but explicitly forbids calling buffer.slice().
    private static Slice slice(Slice target, GpuBuffer buffer, long offset, long bytes) {
        if (SceneResources.VERIFY) {
            SceneResources.GUARD.draw(buffer, offset, bytes);
        }
        return target.set(SceneResources.id(buffer), offset, bytes);
    }

    private static long texture(Object value) {
        return value instanceof TextureViewAndSampler pair ? SceneResources.id(pair.view().texture()) : 0;
    }

    private static boolean semanticDraw;
    private static boolean singlePacket;
    private static int packetIndices;
    private static int packetBase;

    public static MemorySegment instances(int kind, int count, int base) {
        if (writer == null || !singlePacket || packetIndices != count || packetBase != base) {
            return MemorySegment.NULL;
        }
        singlePacket = false;
        return writer.lastInstances(kind);
    }

    private static long opaque = -1;

    public static long opaqueDescriptor() {
        return writer == null || !active() ? -1 : opaque;
    }

    public static boolean terrain() {
        return POLICY.current() == DrawPolicy.Scope.TERRAIN;
    }

    public static int domain() {
        var scope = POLICY.current();
        return scope == DrawPolicy.Scope.TERRAIN ? DrawPolicy.LIT : scope.domain(semanticDraw);
    }

    public static boolean active() {
        return writer != null && POLICY.accepts(0, false, false, TerrainGate.external());
    }

    public static void observe(FrontendRenderPipeline pipeline, Map<String, Object> uniforms, GpuBufferSlice[] vertices, GpuBuffer indices, int indexStride, RenderPass.RenderArea area, int[] rectangles, byte[] constants, boolean indexed, int count, int instances, int first, int base, int firstInstance, int draws, GpuBufferSlice indirect) {
        opaque = -1;
        semanticDraw = false;
        singlePacket = false;
        if (!active() || draws == 0 || indirect == null && (instances == 0 || count == 0)) {
            return;
        }
        var info = Pipelines.get(pipeline);
        int stage = stage(pipeline.subpass());
        boolean input = false;
        if (stage > 1 && !info.standard()) {
            for (var uniform : pipeline.uniforms()) {
                if (uniforms.get(uniform.name()) instanceof GpuTextureView && uniform.inputAttachmentIndex() >= 0) {
                    input = true;
                    break;
                }
            }
        }
        if (!POLICY.accepts(stage, info.standard(), input, TerrainGate.external())) {
            skipped++;
            return;
        }
        if (stage == 1) {
            stageOne++;
        }
        var command = COMMAND.set(indexed, count, instances, first, base, firstInstance, draws);
        var scope = POLICY.current();
        if (info.material() != null && indexed && instances == 1 && firstInstance == 0 && indirect == null && (scope == DrawPolicy.Scope.WORLD || scope == DrawPolicy.Scope.HAND) && semantic(scope, info, uniforms, vertices[0], indices, indexStride, command)) {
            semanticDraw = true;
            return;
        }
        if (rectangles == null) {
            rectangles = DEFAULT_RECTANGLES;
            rectangles[0] = area.x();
            rectangles[1] = area.y();
            rectangles[2] = area.width();
            rectangles[3] = area.height();
        }
        var auto = indexed ? pattern(indices) : null;
        Slice index = indexed && auto == null ? slice(INDEX, indices, 0, indices.size()) : Slice.EMPTY;
        writer.opaque(scope.domain(false), scope.temporal(0), info.raster(), stage, command, rectangles, index, indexed ? indexStride : 0, slice(indirect), constants);
        if (auto != null) {
            if (pending == sequential.length) {
                sequential = Arrays.copyOf(sequential, pending * 2);
                patterns = Arrays.copyOf(patterns, pending * 2);
            }
            sequential[pending] = writer.currentOpaque();
            patterns[pending++] = auto;
        }
        for (int i = 0; i < pipeline.usedVertexBufferSlots().size(); i++) {
            int slot = pipeline.usedVertexBufferSlots().getInt(i);
            writer.vertex(slot, slice(vertices[slot]));
        }
        int mask = 0;
        for (int slot = 0; slot < pipeline.uniforms().size(); slot++) {
            var uniform = pipeline.uniforms().get(slot);
            Object value = uniforms.get(uniform.name());
            if (value instanceof GpuBufferSlice buffer) {
                int kind = switch (uniform.type()) {
                    case UNIFORM_BUFFER -> 0;
                    case TEXEL_BUFFER -> 1;
                    default -> throw new IllegalStateException("Unexpected buffer binding");
                };
                writer.binding(kind, slot, uniform.binding(), slice(buffer), 0);
                if (kind == 0 && slot < 32 && matches(buffer, projection)) {
                    mask |= 1 << slot;
                }
            } else if (value instanceof TextureViewAndSampler pair) {
                long sampler = ((SceneResources.Sampler) pair.sampler()).luciora$samplerId();
                writer.binding(2, slot, uniform.binding(), RESOURCE.set(texture(pair), 0, 0), sampler);
            } else if (value instanceof GpuTextureView attachment) {
                writer.binding(3, slot, uniform.binding(), RESOURCE.set(SceneResources.id(attachment.texture()), 0, 0), 0);
            }
        }
        writer.endOpaque(mask);
        opaque = writer.currentOpaque();
    }

    private static boolean semantic(DrawPolicy.Scope scope, Pipelines.Info info, Map<String, Object> uniforms, GpuBufferSlice vertex, GpuBuffer index, int stride, Command command) {
        DrawWriter.Material material = info.material();
        boolean hand = scope == DrawPolicy.Scope.HAND;
        if (!(uniforms.get("Projection") instanceof GpuBufferSlice activeProjection) || !matches(activeProjection, hand ? hud : projection) || !(uniforms.get("DynamicTransforms") instanceof GpuBufferSlice dynamic)) {
            return false;
        }
        float[] transform = Transforms.read(dynamic, rotation, hand ? null : inverse, TRANSFORM);
        long albedo = texture(uniforms.get("Sampler0"));
        int flags = material.flags();
        boolean glint = (flags & DrawPolicy.GLINT) != 0;
        boolean dissolve = (flags & DrawPolicy.DISSOLVE) != 0;
        long aux = glint || dissolve ? texture(uniforms.get(glint ? "GlintSampler" : "DissolveMaskSampler")) : 0;
        if (transform == null || albedo == 0 || (glint || dissolve) && aux == 0) {
            return false;
        }
        boolean sequential = index == RenderSystem.getSequentialBuffer(PrimitiveTopology.QUADS).getBuffer();
        int vertices = command.count() / 6 * 4;
        long start = (long) command.base() * material.stride();
        long bytes = (long) vertices * material.stride();
        if (command.first() < 0 || command.count() % 6 != 0 || start < 0 || start + bytes > vertex.length() || sequential && command.first() != 0) {
            return false;
        }
        long first = (long) command.first() * stride;
        long size = (long) command.count() * stride;
        // StagedVertexBuffer custom quad indices are local to the draw, even when buffers are pooled.
        Slice ib = sequential ? Slice.EMPTY : slice(INDEX, index, first, size);
        if (SceneResources.VERIFY) {
            SceneResources.GUARD.draw(dynamic.buffer(), dynamic.offset(), dynamic.length());
            SceneResources.GUARD.draw(activeProjection.buffer(), activeProjection.offset(), activeProjection.length());
        }
        var surface = SURFACE.set(scope.domain(true), material, albedo, info.overlay() ? texture(uniforms.get("Sampler1")) : 0, info.lightmap() ? texture(uniforms.get("Sampler2")) : 0, aux, transform, glint ? glintAlpha : 0);
        Slice vb = slice(VERTEX, vertex.buffer(), vertex.offset() + start, bytes);
        int parts = ModelCapture.emit(writer, surface, vertex.buffer(), sequential ? null : index, command, vb, ib, sequential ? 0 : stride, vertices);
        if (parts == 1 && sequential && !hand) {
            // The stock vertex shader applies DynamicTransforms. Only an identity residual
            // may be applied verbatim here. All other draws use their original vertices.
            singlePacket = true;
            for (int i = 0; i < 16; ++i) {
                singlePacket &= transform[i] == (i % 5 == 0 ? 1.0F : 0.0F);
            }
            packetBase = command.base();
            packetIndices = command.count();
        }
        if (hand) {
            extraHand += parts - 1;
        } else {
            extraLit += parts - 1;
        }
        return true;
    }
}
