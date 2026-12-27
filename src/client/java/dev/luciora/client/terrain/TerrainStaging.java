package dev.luciora.client.terrain;

import dev.luciora.diagnostics.LucioraTelemetry;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.nio.ByteBuffer;
import java.util.ArrayDeque;
import java.util.function.ToLongFunction;

/**
 * One epoch owns the slabs. A reservation pins its bytes from the start of copying through tape recording.
 */
final class TerrainStaging implements AutoCloseable {
    private static final int SLAB_BYTES = 2 << 20;
    private static final int MAX_SLABS = 32;
    private final Arena arena = Arena.ofShared();
    private final ArrayDeque<Slab> idle = new ArrayDeque<>();
    private final int slabBytes;
    private final int limit;
    private Slab active;
    private int allocated;
    private int outstanding;
    private boolean closed;

    TerrainStaging() {
        this(SLAB_BYTES, MAX_SLABS);
    }

    TerrainStaging(int slabBytes, int limit) {
        if (slabBytes <= 0 || limit <= 0) {
            throw new IllegalArgumentException("Invalid slab budget");
        }
        this.slabBytes = slabBytes;
        this.limit = limit;
    }

    private static final class Slab {
        final MemorySegment data;
        int cursor;
        int references;

        Slab(MemorySegment data) {
            this.data = data;
        }
    }

    final class Slice implements AutoCloseable {
        private final Slab slab;
        private final int offset;
        private final long poolBytes;
        private final LucioraTelemetry.TelemetryListener listener;
        private Arena overflowArena;
        private ByteBuffer vertices;
        private ByteBuffer indices;
        private boolean released;

        private Slice(Slab slab, int offset, LucioraTelemetry.TelemetryListener listener) {
            this.slab = slab;
            this.offset = offset;
            this.poolBytes = (long) allocated * slabBytes;
            this.listener = listener;
        }

        ByteBuffer vertices() {
            return vertices;
        }

        ByteBuffer indices() {
            return indices;
        }

        private long bytes() {
            return (vertices == null ? 0L : vertices.capacity()) + (indices == null ? 0L : indices.capacity());
        }

        private MemorySegment view(ByteBuffer source, long start) {
            if (source == null) {
                return null;
            }
            // The frontend copies these bytes synchronously. Oversize and burst traffic must not grow the epoch arena.
            return slab == null ? MemorySegment.ofArray(new byte[source.remaining()]) : slab.data.asSlice(start, source.remaining());
        }

        private MemorySegment nativeView(long length, long start) {
            if (length <= 0) {
                return null;
            }
            if (slab != null) {
                return slab.data.asSlice(start, length);
            }
            if (overflowArena == null) {
                overflowArena = Arena.ofShared();
            }
            return overflowArena.allocate(length, 16);
        }

        @Override
        public void close() {
            long start = listener == null ? 0 : System.nanoTime();
            try {
                release(this);
            } finally {
                if (overflowArena != null) {
                    overflowArena.close();
                    overflowArena = null;
                }
            }
            if (listener != null) {
                listener.onTerrainReleased(bytes(), System.nanoTime() - start, false);
            }
        }
    }

    Slice stagePacked(long vertexBytes, ByteBuffer indices, ToLongFunction<MemorySegment> packVertices) {
        var listener = LucioraTelemetry.listener();
        long start = listener == null ? 0 : System.nanoTime();
        long vertexStride = vertexBytes <= 0 ? 0 : (vertexBytes + 15L) & ~15L;
        long size = vertexStride + (indices == null ? 0 : (indices.remaining() + 15L) & ~15L);
        var slice = reserve(size, listener);
        if (slice == null) {
            return null;
        }
        try {
            var vertexData = slice.nativeView(vertexBytes, slice.offset);
            var indexData = slice.view(indices, slice.offset + vertexStride);
            long reserved = listener == null ? 0 : System.nanoTime();
            if (vertexData != null) {
                long written = packVertices.applyAsLong(vertexData);
                if (written < 0 || written > vertexBytes) {
                    throw new IllegalStateException("Packed terrain bytes out of range: " + written);
                }
                slice.vertices = vertexData.asSlice(0, written).asByteBuffer();
            }
            if (indexData != null) {
                slice.indices = indexData.copyFrom(MemorySegment.ofBuffer(indices)).asByteBuffer();
            }
            if (listener != null) {
                listener.onTerrainStaged(slice.bytes(), reserved - start, System.nanoTime() - reserved, slice.slab != null, slice.poolBytes);
            }
            return slice;
        } catch (RuntimeException | Error failure) {
            try {
                release(slice);
            } finally {
                if (slice.overflowArena != null) {
                    slice.overflowArena.close();
                    slice.overflowArena = null;
                }
            }
            throw failure;
        }
    }

    Slice stage(ByteBuffer vertices, ByteBuffer indices) {
        var listener = LucioraTelemetry.listener();
        long start = listener == null ? 0 : System.nanoTime();
        long vertexStride = vertices == null ? 0 : (vertices.remaining() + 15L) & ~15L;
        long size = vertexStride + (indices == null ? 0 : (indices.remaining() + 15L) & ~15L);
        var slice = reserve(size, listener);
        if (slice == null) {
            return null;
        }
        try {
            var vertexData = slice.view(vertices, slice.offset);
            var indexData = slice.view(indices, slice.offset + vertexStride);
            long reserved = listener == null ? 0 : System.nanoTime();
            if (vertexData != null) {
                slice.vertices = vertexData.copyFrom(MemorySegment.ofBuffer(vertices)).asByteBuffer();
            }
            if (indexData != null) {
                slice.indices = indexData.copyFrom(MemorySegment.ofBuffer(indices)).asByteBuffer();
            }
            if (listener != null) {
                listener.onTerrainStaged(slice.bytes(), reserved - start, System.nanoTime() - reserved, slice.slab != null, slice.poolBytes);
            }
            return slice;
        } catch (RuntimeException | Error failure) {
            release(slice);
            throw failure;
        }
    }

    private synchronized Slice reserve(long size, LucioraTelemetry.TelemetryListener listener) {
        if (closed) {
            return null;
        }
        Slab selected = null;
        if (size <= slabBytes) {
            if (active != null && size > slabBytes - active.cursor) {
                if (active.references == 0) {
                    active.cursor = 0;
                } else {
                    // A full slab with live slices is sealed until its last release.
                    active = null;
                }
            }
            if (active == null) {
                active = idle.pollFirst();
                if (active == null && allocated < limit) {
                    active = new Slab(arena.allocate(slabBytes, 16));
                    allocated++;
                }
            }
            selected = active;
        }
        var slice = new Slice(selected, selected == null ? 0 : selected.cursor, listener);
        if (selected != null) {
            selected.cursor += (int) size;
            selected.references++;
        }
        outstanding++;
        return slice;
    }

    private synchronized void release(Slice slice) {
        if (slice.released) {
            throw new IllegalStateException("Terrain staging slice already released");
        }
        slice.released = true;
        var slab = slice.slab;
        if (slab != null && --slab.references == 0 && slab != active) {
            slab.cursor = 0;
            idle.addLast(slab);
        }
        if (--outstanding == 0 && closed) {
            notifyAll();
        }
    }

    // The caller has stopped publication and released the queue. Never wait while holding the dispatcher lock.
    @Override
    public synchronized void close() {
        if (closed) {
            return;
        }
        closed = true;
        boolean interrupted = false;
        while (outstanding != 0) {
            try {
                wait();
            } catch (InterruptedException ignored) {
                interrupted = true;
            }
        }
        if (interrupted) {
            Thread.currentThread().interrupt();
        }
        var listener = LucioraTelemetry.listener();
        long started = listener == null ? 0 : System.nanoTime();
        arena.close();
        if (listener != null) {
            listener.onTerrainReleased(0, System.nanoTime() - started, true);
        }
    }
}
