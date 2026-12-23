package dev.luciora.bridge;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;

import dev.luciora.diagnostics.SceneTelemetry;

/** Only metadata grows. Resolve all interior pointers once after the last append. */
public final class DrawWriter implements AutoCloseable {
    static final int SLICE_SIZE = 24;
    public static final int VERTEX_SLICE = 0;
    public static final int RIGID_INSTANCES = 1;
    public static final int PARTICLE_INSTANCES = 2;
    private static final int HAS_BOUNDS = 16;
    public static final int SEMANTIC_SIZE = 336;
    public static final int RIGID_SIZE = 192;
    public static final int PARTICLE_SIZE = 56;
    static final int OPAQUE_SIZE = 392;
    static final int BINDING_SIZE = 48;
    private final Stream semantic = new Stream();
    private final Stream rigid = new Stream();
    private final Stream particles = new Stream();
    private final Stream opaque = new Stream();
    private final Stream extras = new Stream();
    private int sequence;
    private long current;
    private long bindingStart;

    /** Consecutive instances for the last semantic packet. Sorted and split draws keep the source permutation. */
    public MemorySegment lastInstances(int kind) {
        long at = semantic.used - SEMANTIC_SIZE;
        if (at < 0 || semantic.data.get(JAVA_INT, at + 288) != kind || semantic.data.get(JAVA_INT, at + 84) != 0) {
            return MemorySegment.NULL;
        }
        long first = semantic.data.get(JAVA_INT, at + 292);
        long count = semantic.data.get(JAVA_INT, at + 296);
        int stride = kind == RIGID_INSTANCES ? RIGID_SIZE : PARTICLE_SIZE;
        return (kind == RIGID_INSTANCES ? rigid : particles).data.asSlice(first * stride, count * stride);
    }

    public SceneTelemetry.Geometry geometry() {
        return new SceneTelemetry.Geometry(semantic.view(), SEMANTIC_SIZE, rigid.view(), RIGID_SIZE, particles.view(), PARTICLE_SIZE);
    }

    public static final class Slice {
        public static final Slice EMPTY = new Slice(0, 0, 0);
        private long resource;
        private long offset;
        private long bytes;

        public Slice(long resource, long offset, long bytes) {
            set(resource, offset, bytes);
        }

        public Slice set(long resource, long offset, long bytes) {
            if (this == EMPTY) {
                throw new IllegalStateException("Cannot modify the empty slice");
            }
            this.resource = resource;
            this.offset = offset;
            this.bytes = bytes;
            return this;
        }

        public long resource() {
            return resource;
        }

        public long offset() {
            return offset;
        }

        public long bytes() {
            return bytes;
        }

        void put(MemorySegment data, long base) {
            data.set(JAVA_LONG, base, resource);
            data.set(JAVA_LONG, base + 8, offset);
            data.set(JAVA_LONG, base + 16, bytes);
        }
    }

    public record Material(int layout, int alpha, float cutoff, int flags, int stride) {
    }

    public record Raster(long pipeline, boolean depthTest, boolean depthWrite, int compare, boolean bias, int blend) {
    }

    public static final class Command {
        private boolean indexed;
        private int count;
        private int instances;
        private int first;
        private int base;
        private int firstInstance;
        private int draws;

        public Command(boolean indexed, int count, int instances, int first, int base, int firstInstance, int draws) {
            set(indexed, count, instances, first, base, firstInstance, draws);
        }

        public Command set(boolean indexed, int count, int instances, int first, int base, int firstInstance, int draws) {
            this.indexed = indexed;
            this.count = count;
            this.instances = instances;
            this.first = first;
            this.base = base;
            this.firstInstance = firstInstance;
            this.draws = draws;
            return this;
        }

        public int count() {
            return count;
        }

        public int first() {
            return first;
        }

        public int base() {
            return base;
        }
    }

    public static final class Surface {
        private int domain;
        private Material material;
        private long albedo;
        private long overlay;
        private long lightmap;
        private long aux;
        private float[] transform;
        private float glintAlpha;

        public Surface(int domain, Material material, long albedo, long overlay, long lightmap, long aux,
                       float[] transform, float glintAlpha) {
            set(domain, material, albedo, overlay, lightmap, aux, transform, glintAlpha);
        }

        public Surface set(int domain, Material material, long albedo, long overlay, long lightmap, long aux,
                           float[] transform, float glintAlpha) {
            this.domain = domain;
            this.material = material;
            this.albedo = albedo;
            this.overlay = overlay;
            this.lightmap = lightmap;
            this.aux = aux;
            this.transform = transform;
            this.glintAlpha = glintAlpha;
            return this;
        }

        public int domain() {
            return domain;
        }

        public Material material() {
            return material;
        }

        public float[] transform() {
            return transform;
        }
    }

    public void rigid(int mesh, int materialId, int color, int overlay, int light, boolean history,
                      float[] pose, float[] previous, float[] bounds, float[] uvs, int uvOffset) {
        long base = rigid.reserve(RIGID_SIZE);
        MemorySegment data = rigid.data;
        data.set(JAVA_INT, base, mesh);
        data.set(JAVA_INT, base + 4, materialId);
        data.set(JAVA_INT, base + 8, color);
        data.set(JAVA_INT, base + 12, overlay);
        data.set(JAVA_INT, base + 16, light);
        data.set(JAVA_INT, base + 20, history ? 1 : 0);
        MemorySegment.copy(pose, 0, data, JAVA_FLOAT, base + 24, 16);
        MemorySegment.copy(previous, 0, data, JAVA_FLOAT, base + 88, 16);
        MemorySegment.copy(bounds, 0, data, JAVA_FLOAT, base + 152, 6);
        MemorySegment.copy(uvs, uvOffset, data, JAVA_FLOAT, base + 176, 4);
    }

    /** Source order is xyz, quaternion, scale, UV. */
    public void particles(float[] values, int[] attributes, int count) {
        long base = particles.reserve(Math.multiplyExact(count, PARTICLE_SIZE));
        MemorySegment data = particles.data;
        for (int i = 0; i < count; i++, base += PARTICLE_SIZE) {
            int offset = i * 12;
            MemorySegment.copy(values, offset, data, JAVA_FLOAT, base, 3);
            data.set(JAVA_FLOAT, base + 12, values[offset + 7]);
            MemorySegment.copy(values, offset + 3, data, JAVA_FLOAT, base + 16, 4);
            MemorySegment.copy(values, offset + 8, data, JAVA_FLOAT, base + 32, 4);
            MemorySegment.copy(attributes, i * 2, data, JAVA_INT, base + 48, 2);
        }
    }

    public void vertices(Surface surface, int policy, Slice vertex, Slice index, int indexStride, int start, int count) {
        vertices(surface, policy, vertex, index, indexStride, start, count, 0);
    }

    public void vertices(Surface surface, int policy, Slice vertex, Slice index, int indexStride, int start, int count, int materialId) {
        long base = header(surface, policy, index, indexStride, start, materialId != 0);
        semantic.data.set(JAVA_INT, base + 28, materialId);
        int stride = surface.material.stride;
        semantic.data.set(JAVA_LONG, base + 32, vertex.resource);
        semantic.data.set(JAVA_LONG, base + 40, vertex.offset + (long) start * stride);
        semantic.data.set(JAVA_LONG, base + 48, (long) count * stride);
        semantic.data.set(JAVA_INT, base + 80, stride);
        semantic.data.set(JAVA_INT, base + 88, count);
        semantic.data.set(JAVA_INT, base + 92, count / 4 * 6);
    }

    /** Seal the last count records after appending the entire contiguous run. */
    public void instances(Surface surface, int policy, Slice index, int indexStride, int start, int kind, int count, float[] bounds) {
        int end = Math.toIntExact(kind == RIGID_INSTANCES ? rigid.used / RIGID_SIZE : particles.used / PARTICLE_SIZE);
        long base = header(surface, policy, index, indexStride, start, kind == RIGID_INSTANCES);
        semantic.data.set(JAVA_INT, base + 24, surface.material.flags | HAS_BOUNDS);
        semantic.data.set(JAVA_INT, base + 288, kind);
        semantic.data.set(JAVA_INT, base + 292, end - count);
        semantic.data.set(JAVA_INT, base + 296, count);
        MemorySegment.copy(bounds, 0, semantic.data, JAVA_FLOAT, base + 300, 6);
    }

    private long header(Surface surface, int policy, Slice index, int indexStride, int start, boolean exact) {
        Material material = surface.material;
        long base = semantic.reserve(SEMANTIC_SIZE);
        MemorySegment data = semantic.data;
        data.asSlice(base, SEMANTIC_SIZE).fill((byte) 0);
        data.set(JAVA_INT, base, SEMANTIC_SIZE);
        data.set(JAVA_INT, base + 328, Capabilities.SHADER_REPLACEABLE | Capabilities.VERTEX_POSITION_KNOWN
                | (exact ? Capabilities.EXACT_PRIMITIVE_MATERIAL : 0)
                | (policy == 0 ? Capabilities.MOTION_HISTORY : 0));
        domains[surface.domain] |= data.get(JAVA_INT, base + 328);
        data.set(JAVA_INT, base + 4, surface.domain);
        data.set(JAVA_INT, base + 8, policy);
        data.set(JAVA_INT, base + 12, material.layout);
        data.set(JAVA_INT, base + 16, material.alpha);
        data.set(JAVA_FLOAT, base + 20, material.cutoff);
        data.set(JAVA_INT, base + 24, material.flags);
        index.put(data, base + 56);
        data.set(JAVA_INT, base + 84, indexStride);
        data.set(JAVA_LONG, base + 104, surface.albedo);
        data.set(JAVA_LONG, base + 112, surface.overlay);
        data.set(JAVA_LONG, base + 120, surface.lightmap);
        data.set(JAVA_LONG, base + 128, surface.aux);
        MemorySegment.copy(surface.transform, 0, data, JAVA_FLOAT, base + 136, 36);
        data.set(JAVA_FLOAT, base + 280, surface.glintAlpha);
        data.set(JAVA_INT, base + 284, sequence++);
        data.set(JAVA_INT, base + 324, index.resource == 0 ? 0 : start);
        return base;
    }

    public void opaque(int domain, int policy, Raster raster, int stage, Command command, int[] rectangles,
                       Slice index, int stride, Slice indirect, byte[] constants) {
        current = opaque.reserve(OPAQUE_SIZE);
        MemorySegment data = opaque.data.asSlice(current, OPAQUE_SIZE).fill((byte) 0);
        data.set(JAVA_INT, 0, OPAQUE_SIZE);
        data.set(JAVA_INT, 388, Capabilities.DRAW_PASSTHROUGH);
        data.set(JAVA_INT, 4, domain);
        data.set(JAVA_INT, 8, policy);
        data.set(JAVA_INT, 12, raster.depthTest ? 1 : 0);
        data.set(JAVA_INT, 16, raster.depthWrite ? 1 : 0);
        data.set(JAVA_INT, 20, raster.compare);
        data.set(JAVA_INT, 24, raster.bias ? 1 : 0);
        data.set(JAVA_INT, 28, raster.blend);
        data.set(JAVA_INT, 32, (command.indexed ? 1 : 0) | (indirect.resource != 0 ? 2 : 0) | (rectangles[6] > 0 ? 4 : 0));
        data.set(JAVA_INT, 36, stage);
        data.set(JAVA_LONG, 40, raster.pipeline);
        data.set(JAVA_INT, 48, stride);
        data.set(JAVA_INT, 52, command.count);
        data.set(JAVA_INT, 56, command.instances);
        data.set(JAVA_INT, 60, command.first);
        data.set(JAVA_INT, 64, command.base);
        data.set(JAVA_INT, 68, command.firstInstance);
        data.set(JAVA_INT, 72, command.draws);
        data.set(JAVA_INT, 76, sequence++);
        MemorySegment.copy(rectangles, 0, data, JAVA_INT, 80, 8);
        index.put(data, 304);
        indirect.put(data, 328);
        if (constants != null && constants.length != 0) {
            long start = extras.reserve((constants.length + 7) & ~7);
            MemorySegment.copy(constants, 0, extras.data, JAVA_BYTE, start, constants.length);
            data.set(JAVA_INT, 384, constants.length);
        }
        bindingStart = extras.used;
    }

    public long currentOpaque() {
        return current;
    }

    /** Resolve a canonical index pattern after vanilla has grown its shared index buffers. */
    public void resolveIndex(long draw, Slice index, int stride) {
        if (draw < 0 || draw >= opaque.used || draw % OPAQUE_SIZE != 0) {
            throw new IllegalArgumentException("Unknown opaque draw");
        }
        index.put(opaque.data, draw + 304);
        opaque.data.set(JAVA_INT, draw + 48, stride);
    }

    public void vertex(int slot, Slice vertex) {
        if (slot < 0 || slot >= 8) {
            throw new IllegalArgumentException("Vertex slot out of range");
        }
        vertex.put(opaque.data, current + 112 + (long) slot * SLICE_SIZE);
    }

    public void binding(int kind, int slot, int binding, Slice resource, long sampler) {
        long base = extras.reserve(BINDING_SIZE);
        extras.data.set(JAVA_INT, base, BINDING_SIZE);
        extras.data.set(JAVA_INT, base + 4, kind);
        extras.data.set(JAVA_INT, base + 8, slot);
        extras.data.set(JAVA_INT, base + 12, binding);
        resource.put(extras.data, base + 16);
        extras.data.set(JAVA_LONG, base + 40, sampler);
    }

    public int semanticCapabilities() {
        return semantic.data.get(JAVA_INT, semantic.used - SEMANTIC_SIZE + 328);
    }

    public int wrap(long offset) {
        if (offset < 0 || offset >= opaque.used || offset % OPAQUE_SIZE != 0) {
            throw new IllegalArgumentException("Invalid canvas descriptor");
        }
        int mask = opaque.data.get(JAVA_INT, offset + 364);
        int flags = Capabilities.SAFE_CANVAS_WRAP | (mask == 0 ? 0 : Capabilities.JITTER_REDIRECT);
        opaque.data.set(JAVA_INT, offset + 388, flags);
        return flags;
    }

    public void endOpaque(int projectionMask) {
        long bytes = extras.used - bindingStart;
        opaque.data.set(JAVA_INT, current + 360, Math.toIntExact(bytes / BINDING_SIZE));
        opaque.data.set(JAVA_INT, current + 364, projectionMask);
        opaque.data.set(JAVA_LONG, current + 368, bytes);
    }

    private final int[] domains = new int[4];
    private final int[] published = new int[4];

    /** Union of the capabilities actually emitted in the most recently sealed frame. */
    public int capabilities(int domain) {
        return published[domain];
    }

    void reset() {
        for (int i = 0; i < domains.length; i++) {
            domains[i] = 0;
        }
        semantic.used = 0;
        rigid.used = 0;
        particles.used = 0;
        opaque.used = 0;
        extras.used = 0;
        sequence = 0;
    }

    void finish(MemorySegment frame) {
        long cursor = 0;
        for (long base = 0; base < opaque.used; base += OPAQUE_SIZE) {
            domains[opaque.data.get(JAVA_INT, base + 4)] |= opaque.data.get(JAVA_INT, base + 388);
            int constants = opaque.data.get(JAVA_INT, base + 384);
            if (constants > 0) {
                opaque.data.set(ADDRESS, base + 376, extras.data.asSlice(cursor, constants));
                cursor += (constants + 7) & ~7;
            }
            long bytes = opaque.data.get(JAVA_LONG, base + 368);
            if (bytes > 0) {
                opaque.data.set(ADDRESS, base + 352, extras.data.asSlice(cursor, bytes));
                cursor += bytes;
            }
        }
        if (cursor != extras.used) {
            throw new IllegalStateException("Incomplete opaque draw");
        }
        frame.set(JAVA_INT, 292, Math.toIntExact(semantic.used / SEMANTIC_SIZE));
        System.arraycopy(domains, 0, published, 0, domains.length);
        frame.set(JAVA_INT, 296, Math.toIntExact(opaque.used / OPAQUE_SIZE));
        frame.set(ADDRESS, 376, semantic.data);
        frame.set(ADDRESS, 384, opaque.data);
        frame.set(JAVA_LONG, 392, semantic.used);
        frame.set(JAVA_LONG, 400, opaque.used);
        frame.set(ADDRESS, 432, rigid.data);
        frame.set(ADDRESS, 440, particles.data);
        frame.set(JAVA_LONG, 448, rigid.used);
        frame.set(JAVA_LONG, 456, particles.used);
    }

    @Override
    public void close() {
        semantic.close();
        rigid.close();
        particles.close();
        opaque.close();
        extras.close();
    }

    private static final class Stream implements AutoCloseable {
        private Arena arena;
        private MemorySegment data = MemorySegment.NULL;
        private long used;

        MemorySegment view() {
            return data.asSlice(0, used).asReadOnly();
        }

        long reserve(int length) {
            long start = used;
            if (used + length > data.byteSize()) {
                Arena next = Arena.ofShared();
                MemorySegment grown = next.allocate(Math.max(16384, Math.max(used + length, data.byteSize() * 2)), 8);
                if (arena != null) {
                    MemorySegment.copy(data, 0, grown, 0, used);
                    arena.close();
                }
                arena = next;
                data = grown;
            }
            used += length;
            return start;
        }

        @Override
        public void close() {
            if (arena != null) {
                arena.close();
                arena = null;
                data = MemorySegment.NULL;
                used = 0;
            }
        }
    }
}
