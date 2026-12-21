package dev.luciora.bridge;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;

/** Only metadata grows. Resolve all interior pointers once after the last append. */
public final class DrawWriter implements AutoCloseable {
    static final int SLICE_SIZE = 24;
    static final int SEMANTIC_SIZE = 288;
    static final int OPAQUE_SIZE = 392;
    static final int BINDING_SIZE = 48;
    private final Stream semantic = new Stream();
    private final Stream opaque = new Stream();
    private final Stream extras = new Stream();
    private int sequence;
    private long current;
    private long bindingStart;

    public record Slice(long resource, long offset, long bytes) {
        public static final Slice EMPTY = new Slice(0, 0, 0);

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

    public record Command(boolean indexed, int count, int instances, int first, int base, int firstInstance, int draws) {
    }

    public void semantic(int domain, int policy, Material material, Slice vertex, Slice index, int indexStride,
                         int vertices, Command command, long albedo, long overlay, long lightmap, long aux,
                         float[] transform, float glintAlpha) {
        long base = semantic.reserve(SEMANTIC_SIZE);
        MemorySegment data = semantic.data;
        data.set(JAVA_INT, base, SEMANTIC_SIZE);
        data.set(JAVA_INT, base + 4, domain);
        data.set(JAVA_INT, base + 8, policy);
        data.set(JAVA_INT, base + 12, material.layout);
        data.set(JAVA_INT, base + 16, material.alpha);
        data.set(JAVA_FLOAT, base + 20, material.cutoff);
        data.set(JAVA_INT, base + 24, material.flags);
        data.set(JAVA_INT, base + 28, 0);
        vertex.put(data, base + 32);
        index.put(data, base + 56);
        data.set(JAVA_INT, base + 80, material.stride);
        data.set(JAVA_INT, base + 84, indexStride);
        data.set(JAVA_INT, base + 88, vertices);
        data.set(JAVA_INT, base + 92, command.count);
        data.set(JAVA_INT, base + 96, command.first);
        data.set(JAVA_INT, base + 100, command.base);
        data.set(JAVA_LONG, base + 104, albedo);
        data.set(JAVA_LONG, base + 112, overlay);
        data.set(JAVA_LONG, base + 120, lightmap);
        data.set(JAVA_LONG, base + 128, aux);
        MemorySegment.copy(transform, 0, data, JAVA_FLOAT, base + 136, 36);
        data.set(JAVA_FLOAT, base + 280, glintAlpha);
        data.set(JAVA_INT, base + 284, sequence++);
    }

    public void opaque(int domain, int policy, Raster raster, int stage, Command command, int[] rectangles,
                       Slice index, int stride, Slice indirect, byte[] constants) {
        current = opaque.reserve(OPAQUE_SIZE);
        MemorySegment data = opaque.data.asSlice(current, OPAQUE_SIZE).fill((byte) 0);
        data.set(JAVA_INT, 0, OPAQUE_SIZE);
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

    public void endOpaque(int projectionMask) {
        long bytes = extras.used - bindingStart;
        opaque.data.set(JAVA_INT, current + 360, Math.toIntExact(bytes / BINDING_SIZE));
        opaque.data.set(JAVA_INT, current + 364, projectionMask);
        opaque.data.set(JAVA_LONG, current + 368, bytes);
    }

    void reset() {
        semantic.used = 0;
        opaque.used = 0;
        extras.used = 0;
        sequence = 0;
    }

    void finish(MemorySegment frame) {
        long cursor = 0;
        for (long base = 0; base < opaque.used; base += OPAQUE_SIZE) {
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
        frame.set(JAVA_INT, 296, Math.toIntExact(opaque.used / OPAQUE_SIZE));
        frame.set(ADDRESS, 376, semantic.data);
        frame.set(ADDRESS, 384, opaque.data);
        frame.set(JAVA_LONG, 392, semantic.used);
        frame.set(JAVA_LONG, 400, opaque.used);
    }

    @Override
    public void close() {
        semantic.close();
        opaque.close();
        extras.close();
    }

    private static final class Stream implements AutoCloseable {
        private Arena arena;
        private MemorySegment data = MemorySegment.NULL;
        private long used;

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
