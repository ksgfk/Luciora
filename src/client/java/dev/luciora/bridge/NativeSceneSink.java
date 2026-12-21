package dev.luciora.bridge;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;

public final class NativeSceneSink implements AutoCloseable {
    static final int STATS_SIZE = 120;
    private final NativeBindings bindings;
    private final Arena arena = Arena.ofShared();
    private final MemorySegment output = arena.allocate(STATS_SIZE, 8);
    private final MemorySegment handle;

    public record Stats(int sections, long frame, long epoch, long accepted, long errors, long faces,
                        long solid, long culled, int heaps, int visibleMask, int compact, int translucent, DrawStats draws) {
    }

    public record DrawStats(int lit, int vfx, int ui, int viewModel, int gui, int semantic, int opaque,
                            int projectionMatches, int inlineGlint, int oit) {
        public static final DrawStats EMPTY = new DrawStats(0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    }

    NativeSceneSink(NativeBindings bindings) {
        this.bindings = bindings;
        try {
            check((int) bindings.create.invokeExact(output));
            handle = output.get(ADDRESS, 0);
        } catch (Throwable failure) {
            arena.close();
            throw NativeBindings.propagate(failure);
        }
    }

    private static void check(int status) {
        if (status != NativeBindings.OK) {
            throw new IllegalStateException("Luciora scene validation failed. See native log.");
        }
    }

    private MemorySegment live() {
        if (!arena.scope().isAlive()) {
            throw new IllegalStateException("Scene sink closed");
        }
        return handle;
    }

    public synchronized void registerBuffer(long id, long capacity) {
        register(id, 1, capacity);
    }

    public synchronized void registerTexture(long id) {
        register(id, 2, 0L);
    }

    private void register(long id, int kind, long capacity) {
        if (capacity < 0) {
            throw new IllegalArgumentException("Negative buffer size");
        }
        try {
            check((int) bindings.register.invokeExact(live(), id, kind, capacity));
        } catch (Throwable failure) {
            throw NativeBindings.propagate(failure);
        }
    }

    public synchronized void unregister(long id) {
        try {
            check((int) bindings.unregister.invokeExact(live(), id));
        } catch (Throwable failure) {
            throw NativeBindings.propagate(failure);
        }
    }

    public synchronized void submit(SceneFrameWriter writer) {
        try {
            check((int) bindings.submit.invokeExact(live(), writer.packet()));
        } catch (Throwable failure) {
            throw NativeBindings.propagate(failure);
        }
    }

    public synchronized Stats stats() {
        try {
            output.set(JAVA_INT, 0, STATS_SIZE);
            check((int) bindings.stats.invokeExact(live(), output));
            return new Stats(output.get(JAVA_INT, 4), output.get(JAVA_LONG, 8), output.get(JAVA_LONG, 16),
                    output.get(JAVA_LONG, 24), output.get(JAVA_LONG, 32), output.get(JAVA_LONG, 40),
                    output.get(JAVA_LONG, 48), output.get(JAVA_LONG, 56), output.get(JAVA_INT, 64),
                    output.get(JAVA_INT, 68), output.get(JAVA_INT, 72), output.get(JAVA_INT, 76),
                    new DrawStats(output.get(JAVA_INT, 80), output.get(JAVA_INT, 84), output.get(JAVA_INT, 88),
                            output.get(JAVA_INT, 92), output.get(JAVA_INT, 96), output.get(JAVA_INT, 100),
                            output.get(JAVA_INT, 104), output.get(JAVA_INT, 108), output.get(JAVA_INT, 112),
                            output.get(JAVA_INT, 116)));
        } catch (Throwable failure) {
            throw NativeBindings.propagate(failure);
        }
    }

    @Override
    public synchronized void close() {
        if (arena.scope().isAlive()) {
            bindings.release(handle);
            arena.close();
        }
    }
}
