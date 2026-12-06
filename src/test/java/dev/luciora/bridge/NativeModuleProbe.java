package dev.luciora.bridge;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static org.junit.jupiter.api.Assertions.assertEquals;

import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;

public final class NativeModuleProbe {
    private NativeModuleProbe() {}

    static void assertCompilerState(NativeLibraryLocator.Payload payload, boolean active) throws Throwable {
        var worker = payload.workerPath();
        assertEquals(active && worker.isEmpty(), isNativeModuleLoaded(payload.compilerPath()));
        if (worker.isPresent())
            assertEquals(active, hasCompilerWorker(worker.orElseThrow()));
    }

    private static boolean hasCompilerWorker(Path worker) {
        try (var children = ProcessHandle.current().children()) {
            return children.flatMap(child -> child.info().command().stream())
                .map(Path::of)
                .anyMatch(path -> path.getFileName().equals(worker.getFileName()));
        }
    }

    public static boolean isNativeModuleLoaded(Path modulePath) throws Throwable {
        try (var arena = Arena.ofConfined()) {
            var linker = Linker.nativeLinker();
            if (NativePlatform.current() == NativePlatform.WINDOWS_X64) {
                String name = modulePath.isAbsolute() ? NativePlatform.current().libraryLookupPath(modulePath) : modulePath.toString();
                var getModule = linker.downcallHandle(SymbolLookup.libraryLookup("kernel32.dll", arena).find("GetModuleHandleW").orElseThrow(), FunctionDescriptor.of(ADDRESS, ADDRESS));
                return !MemorySegment.NULL.equals((MemorySegment)getModule.invokeExact(arena.allocateFrom(name, StandardCharsets.UTF_16LE)));
            }
            var lookup = linker.defaultLookup();
            var open = linker.downcallHandle(lookup.find("dlopen").orElseThrow(), FunctionDescriptor.of(ADDRESS, ADDRESS, JAVA_INT));
            var close = linker.downcallHandle(lookup.find("dlclose").orElseThrow(), FunctionDescriptor.of(JAVA_INT, ADDRESS));
            var handle = (MemorySegment)open.invokeExact(arena.allocateFrom(modulePath.toString()), 1 | 4); // RTLD_LAZY | RTLD_NOLOAD
            if (handle.equals(MemorySegment.NULL))
                return false;
            if ((int)close.invokeExact(handle) != 0)
                throw new IllegalStateException("Cannot release module probe reference");
            return true;
        }
    }
}
