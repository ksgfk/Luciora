package dev.luciora.client.rhi;

import dev.luciora.bridge.NativeLibraryLocator;
import dev.luciora.bridge.NativeManifest;
import dev.luciora.bridge.NativePlatform;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.file.Path;
import java.util.List;
import java.util.Objects;
import java.util.concurrent.locks.ReentrantReadWriteLock;
import java.util.function.Function;

import org.slf4j.Logger;

/**
 * Owns the native library and its singleton environment until all device sessions are closed.
 */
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

        public boolean supportedOn(NativePlatform platform) {
            Objects.requireNonNull(platform, "platform");
            return this == VULKAN || platform == NativePlatform.WINDOWS;
        }

        public static List<Backend> supported(NativePlatform platform) {
            Objects.requireNonNull(platform, "platform");
            return platform == NativePlatform.WINDOWS ? List.of(D3D12, VULKAN) : List.of(VULKAN);
        }
    }

    private static volatile NativeEnvironment current;

    public record PackedTerrainLayer(int format, long packedBytes, float[] bounds, int[] ranges) {}

    public static long measureTerrainLayer(int layout, int layer, long srcBytes, int faceCount) {
        return reflect(bindings -> {
            try (var arena = Arena.ofConfined()) {
                var outBytes = arena.allocate(ValueLayout.JAVA_LONG);
                int status = (int) bindings.measureTerrainLayer.invokeExact(layout, layer, srcBytes, faceCount, outBytes);
                NativeBindings.checkStatus("luciora_gpu_measure_terrain_layer", status);
                return outBytes.get(ValueLayout.JAVA_LONG, 0);
            } catch (RuntimeException | Error failure) {
                throw failure;
            } catch (Throwable failure) {
                throw new IllegalStateException("luciora_gpu_measure_terrain_layer", failure);
            }
        });
    }

    public static PackedTerrainLayer packTerrainLayer(int layout, int layer, boolean extendedColor, MemorySegment src, int faceCount, MemorySegment dst) {
        return reflect(bindings -> {
            try (var arena = Arena.ofConfined()) {
                MemorySegment nativeSrc = src.isNative() ? src : arena.allocate(src.byteSize(), 16).copyFrom(src);
                var result = arena.allocate(96, 8);
                int status = (int) bindings.packTerrainLayer.invokeExact(layout, layer, extendedColor ? 1 : 0, nativeSrc, nativeSrc.byteSize(), faceCount, dst, dst.byteSize(), result);
                NativeBindings.checkStatus("luciora_gpu_pack_terrain_layer", status);
                int format = result.get(ValueLayout.JAVA_INT, 4);
                long packedBytes = result.get(ValueLayout.JAVA_LONG, 8);
                float[] bounds = new float[6];
                for (int i = 0; i < 6; ++i) {
                    bounds[i] = result.get(ValueLayout.JAVA_FLOAT, 16L + i * 4L);
                }
                int[] ranges = new int[14];
                for (int i = 0; i < 14; ++i) {
                    ranges[i] = result.get(ValueLayout.JAVA_INT, 40L + i * 4L);
                }
                return new PackedTerrainLayer(format, packedBytes, bounds, ranges);
            } catch (RuntimeException | Error failure) {
                throw failure;
            } catch (Throwable failure) {
                throw new IllegalStateException("luciora_gpu_pack_terrain_layer", failure);
            }
        });
    }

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
            library.bindings().initEnvironment(backend, validation, singleThread);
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

    public NativeProgram compileProgram(String shader, List<NativeProgram.Stages> stages) {
        var lock = compilerLifetime.readLock();
        lock.lock();
        try {
            if (closed)
                throw new IllegalStateException("Native environment is closed");
            return NativeProgram.compile(library.bindings(), shader, backend, stages);
        } finally {
            lock.unlock();
        }
    }

    public NativeRuntime createRuntime() {
        return createRuntime(library.bindings(), null, null);
    }

    public NativeRuntime createRuntime(Path cacheDir) {
        return createRuntime(library.bindings(), null, cacheDir);
    }

    public NativeRuntime createRuntime(NativeSurface compatibleSurface) {
        return createRuntime(library.bindings(), compatibleSurface, null);
    }

    public NativeRuntime createRuntime(NativeSurface compatibleSurface, Path cacheDir) {
        return createRuntime(library.bindings(), compatibleSurface, cacheDir);
    }

    NativeRuntime createRuntime(NativeBindings bindings) {
        return createRuntime(bindings, null, null);
    }

    private NativeRuntime createRuntime(NativeBindings bindings, NativeSurface surface, Path cacheDir) {
        checkOpen();
        if (runtime != null)
            throw new IllegalStateException("Native environment already has a runtime");
        runtime = new NativeRuntime(this, bindings, surface, cacheDir, logger);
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
