package dev.luciora.client;

import java.io.IOException;

import dev.luciora.bridge.NativeBackend;
import dev.luciora.bridge.NativeBindings;
import dev.luciora.bridge.NativePlatform;
import dev.luciora.bridge.NativeRuntime;
import dev.luciora.diagnostics.LucioraDiagnostics;
import net.fabricmc.api.ClientModInitializer;

public final class LucioraClientMod implements ClientModInitializer {
    @Override
    public void onInitializeClient() {
        try {
            NativePlatform platform = NativePlatform.current();
            var loaded = NativeBindings.load(platform);
            if (loaded.isEmpty()) {
                LucioraDiagnostics.info("GPU probe skipped. Set luciora.native.dir or install a Luciora JAR with native libraries.");
                return;
            }
            try (NativeBindings bindings = loaded.get()) {
                for (NativeBackend backend : platform.backends()) {
                    try (NativeRuntime runtime = bindings.createRuntime(backend, false)) {
                        LucioraDiagnostics.info(backend + " GPU " + runtime.deviceInfo().name());
                    } catch (RuntimeException | LinkageError failure) {
                        LucioraDiagnostics.warn("GPU probe failed for " + backend, failure);
                    }
                }
            }
        } catch (IOException | RuntimeException | LinkageError failure) {
            LucioraDiagnostics.warn("Luciora GPU probe unavailable. Continuing with vanilla rendering.", failure);
        }
    }
}
