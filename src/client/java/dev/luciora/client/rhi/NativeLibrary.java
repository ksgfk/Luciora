package dev.luciora.client.rhi;

import dev.luciora.bridge.NativeLibraryLocator;
import dev.luciora.bridge.NativeManifest;

import java.io.IOException;
import java.lang.foreign.Arena;
import java.lang.foreign.SymbolLookup;

import org.slf4j.Logger;

final class NativeLibrary implements AutoCloseable {
    private final NativeLibraryLocator.Payload payload;
    private final Logger logger;
    private final Arena arena;
    private final NativeBindings bindings;
    private boolean closed;

    NativeLibrary(NativeLibraryLocator.Payload payload, Logger logger) {
        this.payload = payload;
        this.logger = logger;
        if (!NativeLibrary.class.getModule().isNativeAccessEnabled()) {
            var error = new IllegalStateException("Enable native access on the Minecraft JVM: --enable-native-access=ALL-UNNAMED");
            closePayload(payload, error);
            throw error;
        }
        NativeManifest manifest = payload.manifest();
        NativeManifest.Component runtime = payload.component();
        arena = Arena.ofShared();
        try {
            SymbolLookup lookup = payload.loadLibrary(arena);
            bindings = new NativeBindings(lookup);
            int abiVersion = bindings.inspect(payload);
            var radray = runtime.dependencies().radray();
            logger.info("Luciora native loaded from {}: {}", payload.source(), payload.library());
            logger.info("Native ABI={} build={} RadRay={} dirty={} config={} CRT={} toolchain={}",
                    abiVersion, runtime.buildId(), radray.commit(), radray.dirty(),
                    manifest.configuration(), manifest.crt(), manifest.toolchain());
        } catch (RuntimeException | Error failure) {
            arena.close();
            closePayload(payload, failure);
            throw failure;
        }
    }

    private static void closePayload(NativeLibraryLocator.Payload payload, Throwable failure) {
        try {
            payload.close();
        } catch (IOException suppressed) {
            failure.addSuppressed(suppressed);
        }
    }

    NativeBindings bindings() {
        if (closed) {
            throw new IllegalStateException("Native library is closed");
        }
        return bindings;
    }

    @Override
    public void close() {
        if (!closed) {
            closed = true;
            // The owning NativeEnvironment must destroy its environment before unloading the library.
            try {
                arena.close();
            } finally {
                try {
                    payload.close();
                } catch (IOException failure) {
                    logger.warn("Failed to clean up temporary native payload: {}", payload.library(), failure);
                }
            }
        }
    }
}
