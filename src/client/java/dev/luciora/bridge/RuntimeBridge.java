package dev.luciora.bridge;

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

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

public final class RuntimeBridge implements LatencyDriver, AutoCloseable {
    private static final int CAPACITY = 64;
    private final Arena arena;
    private final MemorySegment samples;
    private final MemorySegment count;
    private final MethodHandle destroy;
    private final MethodHandle supported;
    private final MethodHandle setMode;
    private final MethodHandle waitFrame;
    private final MethodHandle setMarker;
    private final MethodHandle timings;
    private MemorySegment handle = MemorySegment.NULL;

    public RuntimeBridge(Path nativeCacheDir) throws IOException, NoSuchAlgorithmException {
        // Keep RadRay and its loader globals mapped until process shutdown.
        SymbolLookup lib = SymbolLookup.libraryLookup(NativeLibrary.resolve(nativeCacheDir), Arena.global());
        create = bind(lib, "create_borrowed_vulkan", ADDRESS, ADDRESS);
        destroy = Linker.nativeLinker().downcallHandle(lib.findOrThrow("luciora_runtime_destroy"), FunctionDescriptor.ofVoid(ADDRESS));
        supported = bind(lib, "has_low_latency", ADDRESS);
        setMode = bind(lib, "set_sleep_mode", ADDRESS, JAVA_LONG, JAVA_INT, JAVA_INT, JAVA_INT);
        waitFrame = bind(lib, "sleep", ADDRESS, JAVA_LONG, JAVA_LONG);
        setMarker = bind(lib, "set_latency_marker", ADDRESS, JAVA_LONG, JAVA_LONG, JAVA_INT);
        timings = bind(lib, "get_latency_timings", ADDRESS, JAVA_LONG, ADDRESS, JAVA_INT, ADDRESS);
        arena = Arena.ofConfined();
        samples = arena.allocate(RuntimeLayouts.SAMPLE, CAPACITY);
        count = arena.allocate(JAVA_INT);
    }

    private final MethodHandle create;

    private static MethodHandle bind(SymbolLookup lib, String name, MemoryLayout... args) {
        return Linker.nativeLinker().downcallHandle(lib.findOrThrow("luciora_runtime_" + name), FunctionDescriptor.of(JAVA_INT, args));
    }

    public int open(RuntimeLayouts.Device device) {
        if (!handle.equals(MemorySegment.NULL) || !arena.scope().isAlive()) return INVALID_ARGUMENT;
        try (Arena temp = Arena.ofConfined()) {
            MemorySegment desc = RuntimeLayouts.encode(temp, device);
            MemorySegment out = temp.allocate(ADDRESS);
            int status = (int) create.invokeExact(desc, out);
            if (status == OK) handle = out.get(ADDRESS, 0);
            return status;
        } catch (Throwable failure) {
            throw new IllegalStateException("Cannot borrow Vulkan device", failure);
        }
    }

    public boolean available() {
        try {
            return (int) supported.invokeExact(handle) != 0;
        } catch (Throwable failure) {
            throw new IllegalStateException(failure);
        }
    }

    @Override
    public int mode(long chain, boolean enabled, boolean boost, int intervalUs) {
        try {
            return (int) setMode.invokeExact(handle, chain, enabled ? 1 : 0, boost ? 1 : 0, intervalUs);
        } catch (Throwable failure) {
            throw new IllegalStateException(failure);
        }
    }

    @Override
    public int sleep(long chain, long timeoutNs) {
        try {
            return (int) waitFrame.invokeExact(handle, chain, timeoutNs);
        } catch (Throwable failure) {
            throw new IllegalStateException(failure);
        }
    }

    @Override
    public int mark(long chain, long frame, Marker marker) {
        try {
            return (int) setMarker.invokeExact(handle, chain, frame, marker.ordinal());
        } catch (Throwable failure) {
            throw new IllegalStateException(failure);
        }
    }

    @Override
    public int collect(long chain, long generation, LatencyCollector collector) {
        try {
            int status = (int) timings.invokeExact(handle, chain, samples, CAPACITY, count);
            if (status == OK) collector.read(generation, samples, count.get(JAVA_INT, 0));
            return status;
        } catch (Throwable failure) {
            throw new IllegalStateException(failure);
        }
    }

    @Override
    public void close() {
        if (!arena.scope().isAlive()) return;
        try {
            destroy.invokeExact(handle);
            handle = MemorySegment.NULL;
        } catch (Throwable failure) {
            throw new IllegalStateException(failure);
        } finally {
            arena.close();
        }
    }
}
