package dev.luciora.bridge;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;

import static dev.luciora.bridge.NativeRuntime.bind;
import static dev.luciora.bridge.NativeRuntime.check;
import static dev.luciora.bridge.NativeRuntime.destructor;
import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

public final class SurfaceBridge implements LatencyDriver {
    private final NativeRuntime owner;
    private final MethodHandle createSurface, destroySurface, hidden, marker, timings;
    private final MemorySegment samples, count;
    private static final int CAPACITY = 64;
    private MemorySegment surface = MemorySegment.NULL;

    SurfaceBridge(NativeRuntime owner, SymbolLookup lib, Arena arena) {
        this.owner = owner;
        createSurface = bind(lib, "surface_create", ADDRESS, ADDRESS, ADDRESS);
        destroySurface = destructor(lib, "surface_destroy");
        hidden = bind(lib, "surface_notify_hidden", ADDRESS);
        marker = bind(lib, "surface_set_latency_marker", ADDRESS, JAVA_LONG, JAVA_INT);
        timings = bind(lib, "surface_get_latency_timings", ADDRESS, ADDRESS, JAVA_INT, ADDRESS);
        samples = arena.allocate(SurfaceLayouts.SAMPLE, CAPACITY);
        count = arena.allocate(JAVA_INT);
    }

    void close() {
        if (surface.address() != 0) destroySurface(surface.address());
    }

    private MemorySegment target(long handle) {
        owner.checkThread();
        // Never forward foreign or stale addresses to native code.
        return handle == surface.address() ? surface : MemorySegment.NULL;
    }

    public long createSurface(long hwnd) {
        owner.checkThread();
        try (Arena temp = Arena.ofConfined()) {
            var out = temp.allocate(ADDRESS);
            check("surface_create", (int) createSurface.invokeExact(owner.handle(), MemorySegment.ofAddress(hwnd), out));
            surface = out.get(ADDRESS, 0);
            return surface.address();
        } catch (RuntimeException | Error failure) {
            throw failure;
        } catch (Throwable failure) {
            throw new IllegalStateException(failure);
        }
    }

    public void destroySurface(long handle) {
        var ptr = target(handle);
        if (ptr.address() != handle) throw new IllegalArgumentException("Unknown surface");
        try {
            if (handle != 0) owner.frames().cancel();
            destroySurface.invokeExact(ptr);
            if (handle != 0) surface = MemorySegment.NULL;
        } catch (Throwable failure) {
            throw new IllegalStateException(failure);
        }
    }

    public void notifyHidden(long handle) {
        var ptr = target(handle);
        int status;
        try {
            if (ptr.address() != 0) owner.frames().cancel();
            status = (int) hidden.invokeExact(ptr);
        } catch (Throwable failure) {
            throw new IllegalStateException(failure);
        }
        check("surface_notify_hidden", status);
    }

    @Override public BeginResult beginFrame(long handle, Pacing config) {
        return owner.frames().begin(target(handle), config);
    }

    @Override public void cancelFrame(long handle) {
        if (target(handle).address() != 0) owner.frames().cancel();
    }

    @Override
    public int mark(long handle, long id, Marker value) {
        var ptr = target(handle);
        try {
            return (int) marker.invokeExact(ptr, id, value.ordinal());
        } catch (Throwable failure) {
            throw new IllegalStateException(failure);
        }
    }

    @Override
    public int collect(long handle, long generation, TimingSink sink) {
        var ptr = target(handle);
        try {
            int status = (int) timings.invokeExact(ptr, samples, CAPACITY, count);
            if (status == OK) SurfaceLayouts.readTimings(samples, count.get(JAVA_INT, 0), generation, sink);
            return status;
        } catch (Throwable failure) {
            throw new IllegalStateException(failure);
        }
    }
}
