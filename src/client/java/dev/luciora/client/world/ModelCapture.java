package dev.luciora.client.world;

import com.mojang.blaze3d.vertex.BufferBuilder;
import com.mojang.blaze3d.vertex.DefaultVertexFormat;
import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.blaze3d.vertex.VertexConsumer;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import dev.luciora.bridge.DrawWriter;
import dev.luciora.bridge.DrawWriter.Slice;
import dev.luciora.bridge.DrawWriter.Surface;
import dev.luciora.client.material.MaterialTable;
import dev.luciora.client.mixin.world.BufferBuilderAccessor;
import dev.luciora.client.mixin.world.ParticleStorageAccessor;
import dev.luciora.client.mixin.world.RenderTypeAccessor;
import dev.luciora.client.mixin.world.StagedDrawAccessor;
import dev.luciora.client.renderpearl.CommandTape;
import dev.luciora.client.terrain.GpuWorldScene;
import dev.luciora.diagnostics.ExtractionProfile;

import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.IdentityHashMap;
import java.util.List;

import net.minecraft.client.model.geom.ModelPart;
import net.minecraft.client.renderer.SpriteCoordinateExpander;
import net.minecraft.client.renderer.StagedVertexBuffer.Draw;
import net.minecraft.client.renderer.StagedVertexBuffer.ExecuteInfo;
import net.minecraft.client.renderer.rendertype.RenderType;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.world.item.Item;
import org.lwjgl.system.MemoryUtil;

/**
 * Render-thread side table. Preparation can precede terrain extraction, but only a semantic draw commits records.
 */
public final class ModelCapture {
    public interface Owner {
        long luciora$owner();

        int luciora$material();

        void luciora$owner(long key, int material);
    }

    public interface ItemState {
        void luciora$item(Item item);
    }

    private static final class Submit {
        private static final Submit EMPTY = new Submit();
        private long owner;
        private int material;
    }

    private static final class Binding {
        private GpuBuffer buffer;
        private long offset;
        private int vertexStride;
        private GpuBuffer index;
        private int indexStride;
        private int first;
        private int indices;
        private Draw draw;
        private int next;

        private boolean matches(GpuBuffer vertex, long start, int stride, GpuBuffer custom, int bytes, int firstIndex, int count) {
            return buffer == vertex && offset == start && vertexStride == stride && index == custom && indexStride == bytes && first == firstIndex && indices == count;
        }
    }

    private static final ArrayList<Binding> BINDINGS = new ArrayList<>();
    private static final ArrayList<Submit> SUBMIT_POOL = new ArrayList<>();
    private static final ArrayList<RigidBatch> MODEL_POOL = new ArrayList<>();
    private static final ArrayList<ParticleCapture> PARTICLE_POOL = new ArrayList<>();
    private static int[] heads = new int[64];
    private static int bindings;
    private static int submits;
    private static int modelsUsed;
    private static int particlesUsed;
    private static int[] materials = new int[16];
    private static int depth;
    private static final RigidMeshes MESHES = new RigidMeshes();
    private static final PoseHistory HISTORY = new PoseHistory();
    private static final ArrayDeque<Owner> OWNERS = new ArrayDeque<>();
    private static final IdentityHashMap<PoseStack.Pose, Submit> SUBMITS = new IdentityHashMap<>();
    private static final IdentityHashMap<VertexConsumer, Draw> BUILDERS = new IdentityHashMap<>();
    private static final IdentityHashMap<VertexConsumer, Boolean> ELIGIBLE = new IdentityHashMap<>();
    private static final RigidBakes BAKES = new RigidBakes();
    private static final IdentityHashMap<Draw, RigidBatch> MODELS = new IdentityHashMap<>();
    private static final IdentityHashMap<Draw, ParticleCapture> PARTICLES = new IdentityHashMap<>();
    private static Submit prepared = Submit.EMPTY;
    private static boolean active;

    private ModelCapture() {
    }

    public static void begin() {
        active = true;
    }

    public static void camera(int x, int y, int z, double dx, double dy, double dz) {
        if (ExtractionProfile.current().temporalHistory()) {
            HISTORY.begin(new PoseHistory.Camera(x, y, z, dx, dy, dz));
        }
    }

    public static void end() {
        active = false;
        if (ExtractionProfile.current().temporalHistory()) {
            HISTORY.end();
        }
        prepared = Submit.EMPTY;
        depth = 0;
        submits = 0;
        OWNERS.clear();
        SUBMITS.clear();
        BUILDERS.clear();
        ELIGIBLE.clear();
        BAKES.clear();
        MODELS.clear();
        PARTICLES.clear();
        Arrays.fill(heads, 0);
        while (bindings > 0) {
            var binding = BINDINGS.get(--bindings);
            binding.buffer = null;
            binding.index = null;
            binding.draw = null;
        }
        while (modelsUsed > 0) {
            MODEL_POOL.get(--modelsUsed).clear();
        }
        while (particlesUsed > 0) {
            PARTICLE_POOL.get(--particlesUsed).clear();
        }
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
            if (depth == materials.length) {
                materials = Arrays.copyOf(materials, depth * 2);
            }
            materials[depth++] = id;
        }
    }

    public static void popMaterial() {
        if (active) {
            depth--;
        }
    }

    private static Submit submission(long owner, int material) {
        if (submits == SUBMIT_POOL.size()) {
            SUBMIT_POOL.add(new Submit());
        }
        var entry = SUBMIT_POOL.get(submits++);
        entry.owner = owner;
        entry.material = material;
        return entry;
    }

    private static RigidBatch batch(Draw draw) {
        var batch = MODELS.get(draw);
        if (batch == null) {
            if (modelsUsed == MODEL_POOL.size()) {
                MODEL_POOL.add(new RigidBatch());
            }
            batch = MODEL_POOL.get(modelsUsed++);
            MODELS.put(draw, batch);
        }
        return batch;
    }

    public static void submit(PoseStack.Pose pose) {
        if (active) {
            Owner owner = OWNERS.peek();
            int material = depth == 0 ? 0 : materials[depth - 1];
            if (material == 0 && owner != null) {
                material = owner.luciora$material();
            }
            if (owner != null || material != 0) {
                SUBMITS.put(pose, submission(owner == null ? 0 : owner.luciora$owner(), material));
            }
        }
    }

    public static void prepare(PoseStack.Pose pose) {
        prepared = pose == null ? Submit.EMPTY : SUBMITS.getOrDefault(pose, Submit.EMPTY);
    }

    public static void movingBlock(int material) {
        prepared = submission(0, material);
    }

    public static void builder(VertexConsumer consumer, Draw draw) {
        if (active) {
            BUILDERS.put(consumer, draw);
            int id = prepared.material;
            if (id != 0 || MODELS.containsKey(draw)) {
                batch(draw).material(cursor(consumer), id, MaterialTable.current().entries().get(id).reactiveWeight());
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
    static TextureAtlasSprite sprite(VertexConsumer consumer) {
        if (consumer instanceof SpriteCoordinateExpander expander && expander.mapping() instanceof TextureAtlasSprite sprite) {
            return sprite;
        }
        return null;
    }

    public static void modelBuilder(VertexConsumer consumer, RenderType type) {
        if (active && GpuWorldScene.current() != null && !type.sortOnUpload() && type.format() == DefaultVertexFormat.ENTITY && type.primitiveTopology() == PrimitiveTopology.QUADS && Pipelines.rigid(((RenderTypeAccessor) (Object) type).luciora$pipeline())) {
            ELIGIBLE.put(consumer, true);
        }
    }

    public static boolean defer(int start, ModelPart part, List<ModelPart.Cube> cubes, PoseStack.Pose pose, VertexConsumer consumer, int light, int overlay, int color) {
        if (start < 0 || start % 4 != 0 || !(consumer instanceof BufferBuilder) || !ELIGIBLE.containsKey(consumer) || !pose.pose().isFinite()) {
            return false;
        }
        Draw draw = BUILDERS.get(consumer);
        if (!BAKES.contiguous(draw, start)) {
            return false;
        }
        var mesh = MESHES.get(part, cubes);
        if (mesh == null) {
            return false;
        }
        int count = Math.multiplyExact(mesh.quads(), 4);
        var buffer = (BufferBuilderAccessor) consumer;
        int bytes = Math.multiplyExact(count, DefaultVertexFormat.ENTITY.getVertexSize());
        // Keep vanilla offsets and sequential index counts. Never expose uninitialized staging bytes.
        MemoryUtil.memSet(buffer.luciora$buffer().reserve(bytes), 0, bytes);
        buffer.luciora$vertices(Math.addExact(buffer.luciora$vertices(), count));
        BAKES.append(draw, start + count, cubes, pose, light, overlay, color);
        batch(draw).append(start, start + count, prepared.owner, part, mesh, pose.pose(), color, overlay, light, null);
        return true;
    }

    public static void restore(CommandTape tape, GpuBufferSlice slice, int base) {
        if (slice == null || BAKES.empty()) {
            return;
        }
        long offset = slice.offset() + (long) base * DefaultVertexFormat.ENTITY.getVertexSize();
        for (int chain = heads[bucket(slice.buffer(), offset)]; chain != 0; ) {
            var binding = BINDINGS.get(chain - 1);
            if (binding.buffer == slice.buffer() && binding.offset == offset) {
                BAKES.restore(binding.draw, tape, slice.buffer(), offset);
                return;
            }
            chain = binding.next;
        }
    }

    public static String bakeStats() {
        return BAKES.stats();
    }

    public static void compiled(int start, ModelPart part, List<ModelPart.Cube> cubes, PoseStack.Pose pose, VertexConsumer consumer, int light, int overlay, int color) {
        if (start < 0 || cubes.isEmpty()) {
            return;
        }
        var uv = sprite(consumer);
        if (uv == null && !(consumer instanceof BufferBuilder)) {
            return;
        }
        var mesh = MESHES.get(part, cubes);
        if (mesh != null) {
            Draw draw = BUILDERS.get(unwrap(consumer));
            batch(draw).append(start, cursor(consumer), prepared.owner, part, mesh, pose.pose(), color, overlay, light, uv);
        }
    }

    public static void particles(VertexConsumer builder, ParticleStorageAccessor layer) {
        Draw draw = BUILDERS.get(builder);
        if (draw != null && layer != null && layer.luciora$count() > 0) {
            var capture = PARTICLES.get(draw);
            if (capture == null) {
                if (particlesUsed == PARTICLE_POOL.size()) {
                    PARTICLE_POOL.add(new ParticleCapture());
                }
                capture = PARTICLE_POOL.get(particlesUsed++);
                PARTICLES.put(draw, capture);
            }
            capture.append(layer.luciora$values(), layer.luciora$attributes(), layer.luciora$count());
        }
    }

    private static int bucket(GpuBuffer buffer, long offset) {
        int hash = System.identityHashCode(buffer) ^ Long.hashCode(offset) * 0x9E3779B9;
        return (hash ^ hash >>> 16) & (heads.length - 1);
    }

    private static void link(int position) {
        var binding = BINDINGS.get(position);
        int slot = bucket(binding.buffer, binding.offset);
        binding.next = heads[slot];
        heads[slot] = position + 1;
    }

    public static void bind(Draw draw, ExecuteInfo info) {
        if (active && info != null && info.topology() == PrimitiveTopology.QUADS && (MODELS.containsKey(draw) || PARTICLES.containsKey(draw))) {
            int stride = ((StagedDrawAccessor) draw).luciora$format().getVertexSize();
            if (bindings == BINDINGS.size()) {
                BINDINGS.add(new Binding());
            }
            if (bindings == heads.length) {
                heads = new int[bindings * 2];
                for (int i = 0; i < bindings; i++) {
                    link(i);
                }
            }
            var binding = BINDINGS.get(bindings);
            binding.buffer = info.vertexBuffer();
            binding.offset = (long) info.baseVertex() * stride;
            binding.vertexStride = stride;
            binding.index = info.customIndexBuffer();
            binding.indexStride = binding.index == null ? 0 : info.indexType().bytes;
            binding.first = info.firstIndex();
            binding.indices = info.indexCount();
            binding.draw = draw;
            link(bindings++);
        }
    }

    static int emit(DrawWriter writer, Surface surface, GpuBuffer buffer, GpuBuffer customIndex, DrawWriter.Command command, Slice vb, Slice ib, int stride, int vertices) {
        Draw draw = null;
        int chain = heads[bucket(buffer, vb.offset())];
        while (chain != 0) {
            var binding = BINDINGS.get(chain - 1);
            chain = binding.next;
            if (binding.matches(buffer, vb.offset(), surface.material().stride(), customIndex, stride, command.first(), command.count())) {
                draw = binding.draw;
                break;
            }
        }
        if (draw != null && ((StagedDrawAccessor) draw).luciora$vertexCount() == vertices) {
            var particles = PARTICLES.get(draw);
            var models = MODELS.get(draw);
            if (particles != null && models == null && stride == 0 && surface.domain() == DrawPolicy.LIT && particles.emit(writer, surface, vertices)) {
                return 1;
            }
            if (models != null && particles == null) {
                return models.emit(writer, surface, vb, ib, stride, vertices, ExtractionProfile.current().temporalHistory() ? HISTORY : null);
            }
        }
        var scope = surface.domain() == DrawPolicy.LIT ? DrawPolicy.Scope.WORLD : DrawPolicy.Scope.HAND;
        writer.vertices(surface, scope.temporal(surface.material().flags()), vb, ib, stride, 0, vertices);
        return 1;
    }
}
