package dev.luciora.bridge;

import java.nio.file.Path;
import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import java.io.IOException;
import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;
import java.util.Optional;

public final class NativeBindings implements AutoCloseable {
    static final int ABI_VERSION = 12;
    static final int ABI_INFO_SIZE = 76;
    static final int OK = 0;

    private final NativeLibraryLocator payload;
    private final Arena library;
    final MethodHandle getAbiVersion;
    final MethodHandle queryAbi;
    final MethodHandle create;
    final MethodHandle destroy;
    final MethodHandle register;
    final MethodHandle unregister;
    final MethodHandle setMaterialTable;
    final MethodHandle upsertRigidMesh;
    final MethodHandle removeRigidMesh;
    final MethodHandle submit;
    final MethodHandle stats;
    private int activeSinks;

    public static Optional<NativeBindings> load(NativePlatform platform) throws IOException {
        return load(platform, null);
    }

    public static Optional<NativeBindings> load(NativePlatform platform, Path gameDirectory) throws IOException {
        var located = NativeLibraryLocator.locate(platform, System.getProperty("luciora.native.dir"), gameDirectory,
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
        getAbiVersion = bind(symbols, "luciora_get_abi_version", FunctionDescriptor.of(JAVA_INT));
        queryAbi = bind(symbols, "luciora_query_abi", FunctionDescriptor.of(JAVA_INT, ADDRESS));
        verifyAbi();
        create = bind(symbols, "luciora_create_scene_sink", FunctionDescriptor.of(JAVA_INT, ADDRESS));
        destroy = bind(symbols, "luciora_destroy_scene_sink", FunctionDescriptor.ofVoid(ADDRESS));
        register = bind(symbols, "luciora_register_resource", FunctionDescriptor.of(JAVA_INT, ADDRESS, JAVA_LONG, JAVA_INT, JAVA_LONG));
        unregister = bind(symbols, "luciora_unregister_resource", FunctionDescriptor.of(JAVA_INT, ADDRESS, JAVA_LONG));
        setMaterialTable = bind(symbols, "luciora_set_material_table", FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS, JAVA_INT));
        upsertRigidMesh = bind(symbols, "luciora_upsert_rigid_mesh", FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS));
        removeRigidMesh = bind(symbols, "luciora_remove_rigid_mesh", FunctionDescriptor.of(JAVA_INT, ADDRESS, JAVA_INT));
        submit = bind(symbols, "luciora_submit_scene_frame", FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS));
        stats = bind(symbols, "luciora_query_scene_stats", FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS));
    }

    private static MethodHandle bind(SymbolLookup symbols, String name, FunctionDescriptor descriptor) {
        MemorySegment symbol = symbols.find(name).orElseThrow(() -> new UnsatisfiedLinkError(name));
        return Linker.nativeLinker().downcallHandle(symbol, descriptor);
    }

    private void verifyAbi() {
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment info = arena.allocate(ABI_INFO_SIZE, 4);
            info.set(JAVA_INT, 0, ABI_INFO_SIZE);
            if ((int) getAbiVersion.invokeExact() != ABI_VERSION || (int) queryAbi.invokeExact(info) != OK) {
                throw new UnsatisfiedLinkError("Luciora ABI mismatch");
            }
            int[] expected = {ABI_INFO_SIZE, ABI_VERSION, SceneFrameWriter.FRAME_SIZE, SceneFrameWriter.VIEW_SIZE,
                    SceneFrameWriter.TERRAIN_SIZE, SceneFrameWriter.SECTION_SIZE, SceneFrameWriter.LAYER_SIZE, NativeSceneSink.STATS_SIZE,
                    DrawWriter.SLICE_SIZE, DrawWriter.SEMANTIC_SIZE, DrawWriter.OPAQUE_SIZE, DrawWriter.BINDING_SIZE,
                    NativeSceneSink.MESH_SIZE, DrawWriter.RIGID_SIZE, DrawWriter.PARTICLE_SIZE, NativeSceneSink.MATERIAL_SIZE,
                    NativeSceneSink.RIGID_VERTEX_SIZE, SceneFrameWriter.EXTENSION_SIZE, SceneFrameWriter.ENVIRONMENT_SIZE};
            for (int i = 0; i < expected.length; i++) {
                if (info.getAtIndex(JAVA_INT, i) != expected[i]) {
                    throw new UnsatisfiedLinkError("Luciora ABI mismatch at field " + i);
                }
            }
        } catch (Throwable failure) {
            throw propagate(failure);
        }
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

    public synchronized NativeSceneSink createSceneSink() {
        if (!library.scope().isAlive()) {
            throw new IllegalStateException("Native library is closed");
        }
        NativeSceneSink sink = new NativeSceneSink(this);
        activeSinks++;
        return sink;
    }

    synchronized void release(MemorySegment handle) {
        try {
            destroy.invokeExact(handle);
            activeSinks--;
        } catch (Throwable failure) {
            throw propagate(failure);
        }
    }

    @Override
    public synchronized void close() throws IOException {
        if (activeSinks != 0) {
            throw new IllegalStateException("Close all sinks before unloading the native library");
        }
        if (library.scope().isAlive()) {
            library.close();
            payload.close();
        }
    }
}
