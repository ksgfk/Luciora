package dev.luciora.bridge;

import dev.luciora.bridge.RuntimeLayouts.DeviceInfoData;
import dev.luciora.bridge.RuntimeLayouts.RuntimeFlag;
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

/** Main-thread owner of one runtime and its optional window surface. */
public final class NativeRuntime implements AutoCloseable {
    private final MethodHandle create, destroy;
    private final Arena arena;
    private final Thread thread = Thread.currentThread();
    private final SurfaceBridge surface;
    private final ResourceBridge resources;
    private final FrameBridge frames;
    private final AtlasBridge atlas;
    private final UiBridge ui;
    private MemorySegment runtime = MemorySegment.NULL;

    public NativeRuntime(Path nativeCacheDir) throws IOException, NoSuchAlgorithmException {
        SymbolLookup lib = NativeLibrary.load(nativeCacheDir);
        create = bind(lib, "runtime_create", ADDRESS, ADDRESS, ADDRESS);
        destroy = destructor(lib, "runtime_destroy");
        arena = Arena.ofConfined();
        try {
            frames = new FrameBridge(this, lib, arena);
            surface = new SurfaceBridge(this, lib, arena);
            resources = new ResourceBridge(this, lib, arena);
            atlas = new AtlasBridge(this, lib);
            ui = new UiBridge(frames, lib, arena);
        } catch (RuntimeException | Error failure) {
            arena.close();
            throw failure;
        }
    }

    public SurfaceBridge surface() { return surface; }
    public ResourceBridge resources() { return resources; }
    public FrameBridge frames() { return frames; }
    public AtlasBridge atlas() { return atlas; }
    public UiBridge ui() { return ui; }
    boolean alive() { return arena.scope().isAlive(); }
    MemorySegment handle() { return runtime; }

    static MethodHandle bind(SymbolLookup lib, String name, MemoryLayout... args) {
        return Linker.nativeLinker().downcallHandle(lib.findOrThrow("luciora_" + name), FunctionDescriptor.of(JAVA_INT, args));
    }

    static MethodHandle destructor(SymbolLookup lib, String name) {
        return Linker.nativeLinker().downcallHandle(lib.findOrThrow("luciora_" + name), FunctionDescriptor.ofVoid(ADDRESS));
    }

    static void check(String operation, int status) {
        if (status != LatencyDriver.OK) throw new IllegalStateException(operation + " failed with runtime status " + status);
    }

    void checkThread() {
        if (!arena.scope().isAlive()) throw new IllegalStateException("Runtime bridge closed");
        if (thread != Thread.currentThread()) throw new WrongThreadException("Runtime belongs to the main thread");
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

    public boolean isOpen() { return arena.scope().isAlive() && runtime.address() != 0; }

    void requireDevice() {
        checkThread();
        if (runtime.address() == 0) throw new IllegalStateException("Runtime not open");
    }

    static RuntimeException downcallFailure(Throwable failure) {
        if (failure instanceof Error error) throw error;
        return failure instanceof RuntimeException ex ? ex : new IllegalStateException(failure);
    }

    @Override
    public void close() {
        if (!arena.scope().isAlive()) return;
        checkThread();
        try {
            surface.close();
            destroy.invokeExact(runtime);
            runtime = MemorySegment.NULL;
        } catch (Throwable failure) {
            throw new IllegalStateException(failure);
        } finally {
            arena.close();
        }
    }
}
