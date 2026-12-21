package dev.luciora.client.world;

import java.util.ArrayDeque;
import java.util.HashMap;
import java.util.IdentityHashMap;
import java.util.List;

import com.mojang.blaze3d.vertex.BufferBuilder;
import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.blaze3d.vertex.VertexConsumer;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import dev.luciora.bridge.DrawWriter;
import dev.luciora.bridge.DrawWriter.Slice;
import dev.luciora.bridge.DrawWriter.Surface;
import dev.luciora.bridge.DrawWriter.UvRect;
import dev.luciora.client.material.MaterialTable;
import dev.luciora.client.mixin.world.BufferBuilderAccessor;
import dev.luciora.client.mixin.world.ParticleStorageAccessor;
import dev.luciora.client.mixin.world.StagedDrawAccessor;
import net.minecraft.client.model.geom.ModelPart;
import net.minecraft.client.renderer.SpriteCoordinateExpander;
import net.minecraft.client.renderer.StagedVertexBuffer.Draw;
import net.minecraft.client.renderer.StagedVertexBuffer.ExecuteInfo;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.world.item.Item;

/** Render-thread side table. Preparation can precede terrain extraction, but only a semantic draw commits records. */
public final class ModelCapture {
    public interface Owner {
        long luciora$owner();
        int luciora$material();
        void luciora$owner(long key, int material);
    }

    public interface ItemState {
        void luciora$item(Item item);
    }

    private record Submit(long owner, int material) {
        private static final Submit EMPTY = new Submit(0, 0);
    }

    private record Binding(GpuBuffer buffer, long offset, int vertexStride, GpuBuffer index, int indexStride, int first, int indices) {
    }

    private static final RigidMeshes MESHES = new RigidMeshes();
    private static final PoseHistory HISTORY = new PoseHistory();
    private static final ArrayDeque<Owner> OWNERS = new ArrayDeque<>();
    private static final ArrayDeque<Integer> MATERIALS = new ArrayDeque<>();
    private static final IdentityHashMap<PoseStack.Pose, Submit> SUBMITS = new IdentityHashMap<>();
    private static final IdentityHashMap<VertexConsumer, Draw> BUILDERS = new IdentityHashMap<>();
    private static final IdentityHashMap<Draw, RigidBatch> MODELS = new IdentityHashMap<>();
    private static final IdentityHashMap<Draw, ParticleCapture> PARTICLES = new IdentityHashMap<>();
    private static final HashMap<Binding, Draw> BINDINGS = new HashMap<>();
    private static Submit prepared = Submit.EMPTY;
    private static boolean active;

    private ModelCapture() {
    }

    public static void begin() {
        active = true;
    }

    public static void camera(int x, int y, int z, double dx, double dy, double dz) {
        HISTORY.begin(new PoseHistory.Camera(x, y, z, dx, dy, dz));
    }

    public static void end() {
        active = false;
        HISTORY.end();
        prepared = Submit.EMPTY;
        MATERIALS.clear();
        OWNERS.clear();
        SUBMITS.clear();
        BUILDERS.clear();
        MODELS.clear();
        PARTICLES.clear();
        BINDINGS.clear();
    }

    public static void reset() {
        HISTORY.reset();
    }

    public static void reload() {
        MESHES.clear();
        reset();
    }

    // Flipping the sign bit maps valid block X outside the entity key range, including for BlockPos.ZERO.
    public static long blockKey(long packed) {
        return packed ^ Long.MIN_VALUE;
    }

    public static long entityKey(int id) {
        return Integer.toUnsignedLong(id) + 1;
    }

    public static void push(Owner state) {
        if (active) {
            OWNERS.push(state);
        }
    }

    public static void pop() {
        if (active) {
            OWNERS.pop();
        }
    }

    public static void pushMaterial(int id) {
        if (active) {
            MATERIALS.push(id);
        }
    }

    public static void popMaterial() {
        if (active) {
            MATERIALS.pop();
        }
    }

    public static void submit(PoseStack.Pose pose) {
        if (active) {
            Owner owner = OWNERS.peek();
            int material = MATERIALS.isEmpty() ? 0 : MATERIALS.peek();
            if (material == 0 && owner != null) {
                material = owner.luciora$material();
            }
            if (owner != null || material != 0) {
                SUBMITS.put(pose, new Submit(owner == null ? 0 : owner.luciora$owner(), material));
            }
        }
    }

    public static void prepare(PoseStack.Pose pose) {
        prepared = pose == null ? Submit.EMPTY : SUBMITS.getOrDefault(pose, Submit.EMPTY);
    }

    public static void movingBlock(int material) {
        prepared = new Submit(0, material);
    }

    public static void builder(VertexConsumer consumer, Draw draw) {
        if (active) {
            BUILDERS.put(consumer, draw);
            int id = prepared.material;
            if (id != 0 || MODELS.containsKey(draw)) {
                MODELS.computeIfAbsent(draw, ignored -> new RigidBatch()).material(cursor(consumer), id,
                        MaterialTable.current().entries().get(id).reactiveWeight());
            }
        }
    }

    private static VertexConsumer unwrap(VertexConsumer builder) {
        return builder instanceof SpriteCoordinateExpander sprite ? sprite.delegate() : builder;
    }

    public static int cursor(VertexConsumer consumer) {
        if (!active) {
            return -1;
        }
        VertexConsumer builder = unwrap(consumer);
        Draw draw = BUILDERS.get(builder);
        if (draw == null || !(builder instanceof BufferBuilder)) {
            return -1;
        }
        // Switching builders flushes the previous mesh into Draw, even if we later return to that same Draw.
        return ((StagedDrawAccessor) draw).luciora$vertexCount() + ((BufferBuilderAccessor) builder).luciora$vertices();
    }

    // Arbitrary UvMapping implementations need not be affine. Leave their emitted vertices in the slice.
    static UvRect uvRect(VertexConsumer consumer) {
        if (consumer instanceof BufferBuilder) {
            return UvRect.FULL;
        }
        if (consumer instanceof SpriteCoordinateExpander expander && expander.mapping() instanceof TextureAtlasSprite sprite) {
            return new UvRect(sprite.getU0(), sprite.getU1(), sprite.getV0(), sprite.getV1());
        }
        return null;
    }

    public static void compiled(int start, ModelPart part, List<ModelPart.Cube> cubes, PoseStack.Pose pose,
                                VertexConsumer consumer, int light, int overlay, int color) {
        if (start < 0 || cubes.isEmpty()) {
            return;
        }
        UvRect uv = uvRect(consumer);
        if (uv == null) {
            return;
        }
        var mesh = MESHES.get(part, cubes);
        if (mesh != null) {
            Draw draw = BUILDERS.get(unwrap(consumer));
            MODELS.computeIfAbsent(draw, ignored -> new RigidBatch())
                    .append(start, cursor(consumer), prepared.owner, part, mesh, pose.pose(), color, overlay, light, uv);
        }
    }

    public static void particles(VertexConsumer builder, ParticleStorageAccessor layer) {
        Draw draw = BUILDERS.get(builder);
        if (draw != null && layer != null && layer.luciora$count() > 0) {
            PARTICLES.computeIfAbsent(draw, ignored -> new ParticleCapture())
                    .append(layer.luciora$values(), layer.luciora$attributes(), layer.luciora$count());
        }
    }

    public static void bind(Draw draw, ExecuteInfo info) {
        if (active && info != null && info.topology() == PrimitiveTopology.QUADS
                && (MODELS.containsKey(draw) || PARTICLES.containsKey(draw))) {
            int stride = ((StagedDrawAccessor) draw).luciora$format().getVertexSize();
            BINDINGS.put(new Binding(info.vertexBuffer(), (long) info.baseVertex() * stride, stride, info.customIndexBuffer(),
                    info.customIndexBuffer() == null ? 0 : info.indexType().bytes, info.firstIndex(), info.indexCount()), draw);
        }
    }

    static int emit(DrawWriter writer, Surface surface, GpuBuffer buffer, GpuBuffer customIndex, DrawWriter.Command command,
                    Slice vb, Slice ib, int stride, int vertices) {
        Draw draw = BINDINGS.get(new Binding(buffer, vb.offset(), surface.material().stride(), customIndex, stride,
                command.first(), command.count()));
        if (draw != null && ((StagedDrawAccessor) draw).luciora$vertexCount() == vertices) {
            var particles = PARTICLES.get(draw);
            var models = MODELS.get(draw);
            if (particles != null && models == null && stride == 0 && surface.domain() == DrawPolicy.LIT
                    && particles.emit(writer, surface, vertices)) {
                return 1;
            }
            if (models != null && particles == null) {
                return models.emit(writer, surface, vb, ib, stride, vertices, HISTORY);
            }
        }
        var scope = surface.domain() == DrawPolicy.LIT ? DrawPolicy.Scope.WORLD : DrawPolicy.Scope.HAND;
        writer.vertices(surface, scope.temporal(surface.material().flags()), vb, ib, stride, 0, vertices);
        return 1;
    }
}
