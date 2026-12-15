package dev.luciora.bridge;

import static java.lang.foreign.MemoryLayout.PathElement.groupElement;
import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_INT;

import java.io.IOException;
import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.StructLayout;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;
import java.util.Optional;

public final class NativeBindings implements AutoCloseable {
    static final int ABI_VERSION = 1;
    static final int OK = 0;
    static final int VALIDATION = 1;
    static final StructLayout ABI_INFO = MemoryLayout.structLayout(
            JAVA_INT.withName("abi_info_size"), JAVA_INT.withName("abi_version"),
            JAVA_INT.withName("runtime_desc_size"), JAVA_INT.withName("device_info_size"));
    static final StructLayout RUNTIME_DESC = MemoryLayout.structLayout(
            JAVA_INT.withName("struct_size"), JAVA_INT.withName("backend"), JAVA_INT.withName("flags"));
    static final StructLayout DEVICE_INFO = MemoryLayout.structLayout(
            JAVA_INT.withName("struct_size"), JAVA_INT.withName("backend"),
            MemoryLayout.sequenceLayout(256, JAVA_BYTE).withName("device_name"),
            JAVA_INT.withName("vendor_id"), JAVA_INT.withName("direct_queue_count"),
            JAVA_INT.withName("max_texture_2d_dimension"), JAVA_INT.withName("timestamp_queries"));

    private final NativeLibraryLocator payload;
    private final Arena library;
    final MethodHandle getAbiVersion;
    final MethodHandle queryAbi;
    final MethodHandle create;
    final MethodHandle destroy;
    final MethodHandle queryDevice;
    private int activeRuntimes;

    public static Optional<NativeBindings> load(NativePlatform platform) throws IOException {
        var located = NativeLibraryLocator.locate(platform, System.getProperty("luciora.native.dir"),
                NativeBindings.class.getClassLoader());
        if (located.isEmpty()) {
            return Optional.empty();
        }
        NativeLibraryLocator payload = located.get();
        Arena library = Arena.ofShared();
        try {
            return Optional.of(new NativeBindings(payload, library));
        } catch (RuntimeException | Error failure) {
            library.close();
            payload.close();
            throw failure;
        }
    }

    private NativeBindings(NativeLibraryLocator payload, Arena library) {
        this.payload = payload;
        this.library = library;
        SymbolLookup symbols = SymbolLookup.libraryLookup(payload.library(), library);
        getAbiVersion = bind(symbols, "lc_get_abi_version", FunctionDescriptor.of(JAVA_INT));
        queryAbi = bind(symbols, "lc_query_abi", FunctionDescriptor.of(JAVA_INT, ADDRESS));
        verifyAbi();
        create = bind(symbols, "lc_create_runtime", FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS));
        destroy = bind(symbols, "lc_destroy_runtime", FunctionDescriptor.ofVoid(ADDRESS));
        queryDevice = bind(symbols, "lc_query_device_info", FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS));
    }

    private static MethodHandle bind(SymbolLookup symbols, String name, FunctionDescriptor descriptor) {
        MemorySegment symbol = symbols.find(name).orElseThrow(() -> new UnsatisfiedLinkError(name));
        return Linker.nativeLinker().downcallHandle(symbol, descriptor);
    }

    private void verifyAbi() {
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment info = sized(arena, ABI_INFO);
            if ((int) getAbiVersion.invokeExact() != ABI_VERSION || (int) queryAbi.invokeExact(info) != OK
                    || field(info, ABI_INFO, "abi_info_size") != ABI_INFO.byteSize()
                    || field(info, ABI_INFO, "abi_version") != ABI_VERSION
                    || field(info, ABI_INFO, "runtime_desc_size") != RUNTIME_DESC.byteSize()
                    || field(info, ABI_INFO, "device_info_size") != DEVICE_INFO.byteSize()) {
                throw new UnsatisfiedLinkError("Luciora ABI version or record size mismatch");
            }
        } catch (Throwable failure) {
            throw propagate(failure);
        }
    }

    static MemorySegment sized(Arena arena, StructLayout layout) {
        MemorySegment record = arena.allocate(layout);
        record.set(JAVA_INT, 0, Math.toIntExact(layout.byteSize()));
        return record;
    }

    static int field(MemorySegment record, StructLayout layout, String name) {
        return record.get(JAVA_INT, layout.byteOffset(groupElement(name)));
    }

    static RuntimeException propagate(Throwable failure) {
        if (failure instanceof Error error) {
            throw error;
        }
        if (failure instanceof RuntimeException exception) {
            return exception;
        }
        return new IllegalStateException("Luciora native call failed", failure);
    }

    public synchronized NativeRuntime createRuntime(NativeBackend backend, boolean validation) {
        if (!library.scope().isAlive()) {
            throw new IllegalStateException("Native library is closed");
        }
        NativeRuntime runtime = new NativeRuntime(this, backend, validation);
        activeRuntimes++;
        return runtime;
    }

    synchronized void release(MemorySegment handle) {
        try {
            destroy.invokeExact(handle);
            activeRuntimes--;
        } catch (Throwable failure) {
            throw propagate(failure);
        }
    }

    @Override
    public synchronized void close() throws IOException {
        if (activeRuntimes != 0) {
            throw new IllegalStateException("Close all runtimes before unloading the native library");
        }
        if (library.scope().isAlive()) {
            library.close();
            payload.close();
        }
    }
}
