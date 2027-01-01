package dev.luciora.bridge;

import dev.luciora.bridge.RuntimeLayouts.DeviceInfoData;
import dev.luciora.bridge.RuntimeLayouts.PresentResult;
import dev.luciora.bridge.RuntimeLayouts.RuntimeFlag;
import dev.luciora.diagnostics.LatencyCollector;
import java.io.IOException;
import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;
import java.nio.file.Path;
import java.security.NoSuchAlgorithmException;
import java.util.Set;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

/** Main-thread owner of one runtime and its optional window surface. */
public final class RuntimeBridge implements LatencyDriver, AutoCloseable {
    private static final int CAPACITY = 64;
    private final MethodHandle create, destroy, createSurface, destroySurface, hidden, begin, present, marker, timings;
    private final Arena arena;
    private final MemorySegment pacing, frame, result, frameId, paced, samples, count;
    private MemorySegment runtime = MemorySegment.NULL;
    private MemorySegment surface = MemorySegment.NULL;

    public RuntimeBridge(Path nativeCacheDir) throws IOException, NoSuchAlgorithmException {
        // Keep RadRay and its loader globals mapped until process shutdown.
        SymbolLookup lib = SymbolLookup.libraryLookup(NativeLibrary.resolve(nativeCacheDir), Arena.global());
        create = bind(lib, "runtime_create", ADDRESS, ADDRESS, ADDRESS);
        destroy = destructor(lib, "runtime_destroy");
        createSurface = bind(lib, "surface_create", ADDRESS, ADDRESS, ADDRESS);
        destroySurface = destructor(lib, "surface_destroy");
        hidden = bind(lib, "surface_notify_hidden", ADDRESS);
        begin = bind(lib, "surface_begin_frame", ADDRESS, ADDRESS, ADDRESS, ADDRESS);
        present = bind(lib, "surface_present", ADDRESS, ADDRESS, ADDRESS);
        marker = bind(lib, "surface_set_latency_marker", ADDRESS, JAVA_LONG, JAVA_INT);
        timings = bind(lib, "surface_get_latency_timings", ADDRESS, ADDRESS, JAVA_INT, ADDRESS);
        arena = Arena.ofConfined();
        pacing = arena.allocate(RuntimeLayouts.PACING_DESC);
        frame = arena.allocate(RuntimeLayouts.FRAME_DESC);
        result = arena.allocate(RuntimeLayouts.PRESENT_RESULT);
        frameId = arena.allocate(JAVA_LONG);
        paced = arena.allocate(JAVA_INT);
        samples = arena.allocate(RuntimeLayouts.SAMPLE, CAPACITY);
        count = arena.allocate(JAVA_INT);
    }

    private static MethodHandle bind(SymbolLookup lib, String name, MemoryLayout... args) {
        return Linker.nativeLinker().downcallHandle(lib.findOrThrow("luciora_" + name), FunctionDescriptor.of(JAVA_INT, args));
    }

    private static MethodHandle destructor(SymbolLookup lib, String name) {
        return Linker.nativeLinker().downcallHandle(lib.findOrThrow("luciora_" + name), FunctionDescriptor.ofVoid(ADDRESS));
    }

    private static void check(String operation, int status) {
        if (status != OK) throw new IllegalStateException(operation + " failed with runtime status " + status);
    }

    private void checkThread() {
        if (!arena.scope().isAlive()) throw new IllegalStateException("Runtime bridge closed");
        if (!frame.isAccessibleBy(Thread.currentThread())) throw new WrongThreadException("Runtime belongs to the main thread");
    }

    private MemorySegment target(long handle) {
        checkThread();
        // Never forward foreign or stale addresses to native code.
        return handle == surface.address() ? surface : MemorySegment.NULL;
    }

    public DeviceInfoData open(long compatibleHwnd, Set<RuntimeFlag> flags, GraphicsBackend backend) {
        checkThread();
        if (runtime.address() != 0) throw new IllegalStateException("Runtime already open");
        try (Arena temp = Arena.ofConfined()) {
            var desc = RuntimeLayouts.encode(temp, compatibleHwnd, flags, backend);
            var out = temp.allocate(ADDRESS);
            var info = temp.allocate(RuntimeLayouts.DEVICE_INFO);
            check("runtime_create", (int) create.invokeExact(desc, out, info));
            runtime = out.get(ADDRESS, 0);
            return RuntimeLayouts.decode(info);
        } catch (RuntimeException | Error failure) {
            throw failure;
        } catch (Throwable failure) {
            throw new IllegalStateException(failure);
        }
    }

    public long createSurface(long hwnd) {
        checkThread();
        try (Arena temp = Arena.ofConfined()) {
            var out = temp.allocate(ADDRESS);
            check("surface_create", (int) createSurface.invokeExact(runtime, MemorySegment.ofAddress(hwnd), out));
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
            status = (int) hidden.invokeExact(ptr);
        } catch (Throwable failure) {
            throw new IllegalStateException(failure);
        }
        check("surface_notify_hidden", status);
    }

    @Override
    public BeginResult beginFrame(long handle, Pacing config) {
        var ptr = target(handle);
        if (config == null || config.waitTimeoutMs() < 0 || config.minimumIntervalUs() < 0) {
            return new BeginResult(INVALID_ARGUMENT, 0, false);
        }
        RuntimeLayouts.writePacing(pacing, 0, config);
        try {
            int status = (int) begin.invokeExact(ptr, pacing, frameId, paced);
            return new BeginResult(status, frameId.get(JAVA_LONG, 0), paced.get(JAVA_INT, 0) != 0);
        } catch (Throwable failure) {
            throw new IllegalStateException(failure);
        }
    }

    public PresentResult present(long handle, long id, Pacing config, int width, int height, float r, float g, float b, float a,
                                 boolean forceRecreate) {
        var ptr = target(handle);
        if (config == null || config.waitTimeoutMs() < 0 || config.minimumIntervalUs() < 0) {
            throw new IllegalArgumentException("Invalid frame pacing");
        }
        if (width < 0 || height < 0) throw new IllegalArgumentException("Negative frame extent");
        RuntimeLayouts.writeFrame(frame, id, config, width, height, r, g, b, a, forceRecreate);
        int status;
        try {
            status = (int) present.invokeExact(ptr, frame, result);
        } catch (Throwable failure) {
            throw new IllegalStateException(failure);
        }
        check("surface_present", status);
        return new PresentResult(result.get(JAVA_INT, 0) != 0, result.get(JAVA_INT, 4) != 0);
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
    public int collect(long handle, long generation, LatencyCollector collector) {
        var ptr = target(handle);
        try {
            int status = (int) timings.invokeExact(ptr, samples, CAPACITY, count);
            if (status == OK) collector.read(generation, samples, count.get(JAVA_INT, 0));
            return status;
        } catch (Throwable failure) {
            throw new IllegalStateException(failure);
        }
    }

    @Override
    public void close() {
        if (!arena.scope().isAlive()) return;
        checkThread();
        try {
            if (surface.address() != 0) destroySurface(surface.address());
            destroy.invokeExact(runtime);
            runtime = MemorySegment.NULL;
        } catch (Throwable failure) {
            throw new IllegalStateException(failure);
        } finally {
            arena.close();
        }
    }
}
