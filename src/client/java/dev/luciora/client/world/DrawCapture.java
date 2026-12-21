package dev.luciora.client.world;

import java.util.ArrayList;
import java.util.IdentityHashMap;
import java.util.Map;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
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
import net.minecraft.client.renderer.RenderPassLayouts;
import org.joml.Matrix4fc;

/** Only the render thread observes draws. The frontend owns all bound objects. */
public final class DrawCapture {
    private static final DrawPolicy POLICY = new DrawPolicy();
    private static final IdentityHashMap<Object, Long> SAMPLERS = new IdentityHashMap<>();
    private static final float[] TRANSFORM = new float[36];
    private static final ArrayList<Sequential> SEQUENTIAL = new ArrayList<>();
    private static long nextSampler;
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
        frame.worldProjection(slice(projection));
        push(DrawPolicy.Scope.WORLD);
    }

    public static void hand(GpuBufferSlice buffer) {
        hud = buffer;
        push(DrawPolicy.Scope.HAND);
    }

    public static void push(DrawPolicy.Scope scope) {
        if (writer != null) {
            POLICY.push(scope);
        }
    }

    public static void pop() {
        if (writer != null) {
            POLICY.pop();
        }
    }

    private record Sequential(long draw, RenderSystem.AutoStorageIndexBuffer pattern) {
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
        for (Sequential ref : SEQUENTIAL) {
            writer.resolveIndex(ref.draw, slice(ref.pattern.getBuffer().slice()), ref.pattern.type().bytes);
        }
        SEQUENTIAL.clear();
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

    public static void samplerClosed(Object sampler) {
        SAMPLERS.remove(sampler);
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
        return slice(value.buffer(), value.offset(), value.length());
    }

    // TransientGpuBuffer supports references but explicitly forbids calling buffer.slice().
    private static Slice slice(GpuBuffer buffer, long offset, long bytes) {
        SceneResources.GUARD.draw(buffer, offset, bytes);
        return new Slice(SceneResources.id(buffer), offset, bytes);
    }

    private static long texture(Object value) {
        return value instanceof TextureViewAndSampler pair ? SceneResources.id(pair.view().texture()) : 0;
    }

    public static boolean active() {
        return writer != null && POLICY.accepts(0, false, false);
    }

    public static void observe(FrontendRenderPipeline pipeline, Map<String, Object> uniforms, GpuBufferSlice[] vertices,
                               GpuBuffer indices, int indexStride, int[] rectangles, byte[] constants, Command command,
                               GpuBufferSlice indirect) {
        if (!active() || command.draws() == 0 || indirect == null && (command.instances() == 0 || command.count() == 0)) {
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
        if (!POLICY.accepts(stage, info.standard(), input)) {
            skipped++;
            return;
        }
        if (stage == 1) {
            stageOne++;
        }
        var scope = POLICY.current();
        if (info.material() != null && command.indexed() && command.instances() == 1 && command.firstInstance() == 0
                && indirect == null && (scope == DrawPolicy.Scope.WORLD || scope == DrawPolicy.Scope.HAND)
                && semantic(scope, info, uniforms, vertices[0], indices, indexStride, command)) {
            return;
        }
        var auto = command.indexed() ? pattern(indices) : null;
        Slice index = command.indexed() && auto == null ? slice(indices, 0, indices.size()) : Slice.EMPTY;
        writer.opaque(scope.domain(false), scope.temporal(0), info.raster(), stage, command, rectangles, index,
                command.indexed() ? indexStride : 0, slice(indirect), constants);
        if (auto != null) {
            SEQUENTIAL.add(new Sequential(writer.currentOpaque(), auto));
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
                long sampler = SAMPLERS.computeIfAbsent(pair.sampler(), ignored -> ++nextSampler);
                writer.binding(2, slot, uniform.binding(), new Slice(texture(pair), 0, 0), sampler);
            } else if (value instanceof GpuTextureView attachment) {
                writer.binding(3, slot, uniform.binding(), new Slice(SceneResources.id(attachment.texture()), 0, 0), 0);
            }
        }
        writer.endOpaque(mask);
    }

    private static boolean semantic(DrawPolicy.Scope scope, Pipelines.Info info, Map<String, Object> uniforms,
                                    GpuBufferSlice vertex, GpuBuffer index, int stride, Command command) {
        DrawWriter.Material material = info.material();
        boolean hand = scope == DrawPolicy.Scope.HAND;
        if (!(uniforms.get("Projection") instanceof GpuBufferSlice activeProjection)
                || !matches(activeProjection, hand ? hud : projection)
                || !(uniforms.get("DynamicTransforms") instanceof GpuBufferSlice dynamic)) {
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
        if (command.first() < 0 || command.count() % 6 != 0 || start < 0 || start + bytes > vertex.length()
                || sequential && command.first() != 0) {
            return false;
        }
        long first = (long) command.first() * stride;
        long size = (long) command.count() * stride;
        // StagedVertexBuffer custom quad indices are local to the draw, even when buffers are pooled.
        Slice ib = sequential ? Slice.EMPTY : slice(index, first, size);
        SceneResources.GUARD.draw(dynamic.buffer(), dynamic.offset(), dynamic.length());
        SceneResources.GUARD.draw(activeProjection.buffer(), activeProjection.offset(), activeProjection.length());
        var surface = new DrawWriter.Surface(scope.domain(true), material, albedo, info.overlay() ? texture(uniforms.get("Sampler1")) : 0,
                info.lightmap() ? texture(uniforms.get("Sampler2")) : 0, aux, transform, glint ? glintAlpha : 0);
        Slice vb = slice(vertex.buffer(), vertex.offset() + start, bytes);
        int parts = ModelCapture.emit(writer, surface, vertex.buffer(), sequential ? null : index, command,
                vb, ib, sequential ? 0 : stride, vertices);
        if (hand) {
            extraHand += parts - 1;
        } else {
            extraLit += parts - 1;
        }
        return true;
    }
}
