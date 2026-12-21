package dev.luciora.client.rhi;

import java.io.IOException;
import java.nio.file.Path;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.concurrent.locks.ReentrantReadWriteLock;
import java.util.function.Function;
import org.slf4j.Logger;

/** Owns the native library and its singleton environment until all device sessions are closed. */
public final class NativeEnvironment implements AutoCloseable {
    public enum Backend {
        D3D12(1, "d3d12"),
        VULKAN(2, "vulkan");

        private final int nativeValue;
        private final String propertyValue;

        Backend(int nativeValue, String propertyValue) {
            this.nativeValue = nativeValue;
            this.propertyValue = propertyValue;
        }

        int nativeValue() {
            return nativeValue;
        }
        public String propertyValue() {
            return propertyValue;
        }

        public static Backend fromProperty(String value) {
            return switch (value) {
                case "d3d12" -> D3D12;
                case "vulkan" -> VULKAN;
                default -> throw new IllegalArgumentException("Invalid luciora.rhi.backend='" + value + "'; expected d3d12 or vulkan");
            };
        }
    }

    private static volatile NativeEnvironment current;

    static <T> T reflect(Function<NativeBindings, T> operation) {
        var env = Objects.requireNonNull(current, "Shader reflection needs an active native environment");
        var lock = env.compilerLifetime.readLock();
        lock.lock();
        try {
            if (env.closed)
                throw new IllegalStateException("Native environment is closed");
            return operation.apply(env.library.bindings());
        } finally {
            lock.unlock();
        }
    }

    public long shaderToolchain() {
        return library.bindings().shaderToolchain;
    }

    private final Thread owner = Thread.currentThread();
    private final Backend backend;
    private final NativeManifest manifest;
    private final NativeLibrary library;
    private final ReentrantReadWriteLock compilerLifetime = new ReentrantReadWriteLock();
    private final Logger logger;
    private NativeRuntime runtime;
    private boolean closed;

    public NativeEnvironment(NativeLibraryLocator.Payload payload, Backend backend, boolean validation, Logger logger) {
        this(payload, backend, validation, false, logger);
    }

    public NativeEnvironment(NativeLibraryLocator.Payload payload, Backend backend, boolean validation, boolean singleThread, Logger logger) {
        this.backend = Objects.requireNonNull(backend, "backend");
        this.logger = Objects.requireNonNull(logger, "logger");
        manifest = payload.manifest();
        library = new NativeLibrary(payload, logger);
        try {
            library.bindings().initEnvironment(backend, validation, singleThread, payload.compilerLookupPath());
        } catch (RuntimeException | Error failure) {
            // A failed init never acquires the singleton, including duplicate init.
            library.close();
            throw failure;
        }
        current = this;
        logger.info("Luciora native environment initialized: backend={} driver validation={}", backend.propertyValue(), validation);
    }

    public Backend backend() {
        return backend;
    }

    public NativeManifest manifest() {
        return manifest;
    }

    /** Compiles CPU shader assets on the calling executor and atomically publishes the pack. */
    public NativeShaderPack compileShaderPack(String descriptor, Map<String, byte[]> sources, List<Path> includeDirs, Path destination) throws IOException {
        var lock = compilerLifetime.readLock();
        lock.lock();
        try {
            if (closed)
                throw new IllegalStateException("Native environment is closed");
            return NativeShaderPack.compile(library.bindings(), descriptor, sources, includeDirs, destination);
        } finally {
            lock.unlock();
        }
    }

    public NativeRuntime createRuntime() {
        return createRuntime(library.bindings(), null);
    }

    public NativeRuntime createRuntime(NativeSurface compatibleSurface) {
        return createRuntime(library.bindings(), compatibleSurface);
    }

    NativeRuntime createRuntime(NativeBindings bindings) {
        return createRuntime(bindings, null);
    }

    private NativeRuntime createRuntime(NativeBindings bindings, NativeSurface surface) {
        checkOpen();
        if (runtime != null)
            throw new IllegalStateException("Native environment already has a runtime");
        runtime = new NativeRuntime(this, bindings, surface, logger);
        return runtime;
    }

    void releasedRuntime(NativeRuntime value) {
        if (runtime != value)
            throw new IllegalStateException("Runtime owner mismatch");
        runtime = null;
    }

    void checkThread() {
        if (Thread.currentThread() != owner)
            throw new IllegalStateException("Native environment must be used on its initializing thread");
    }

    void checkOpen() {
        checkThread();
        if (closed)
            throw new IllegalStateException("Native environment is closed");
    }

    @Override
    public void close() {
        checkThread();
        if (closed)
            return;
        if (runtime != null)
            throw new IllegalStateException("Close the runtime before closing the native environment");
        var lock = compilerLifetime.writeLock();
        lock.lock();
        try {
            library.bindings().destroyEnvironment();
            current = null;
            logger.info("Luciora native environment destroyed");
            library.close();
            closed = true;
        } finally {
            lock.unlock();
        }
        logger.info("Luciora native library closed");
    }
}
