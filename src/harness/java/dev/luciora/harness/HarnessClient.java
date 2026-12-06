package dev.luciora.harness;

import dev.luciora.harness.benchmark.BenchmarkSession;
import dev.luciora.harness.validation.VisualValidation;
import net.fabricmc.api.ClientModInitializer;
import org.slf4j.LoggerFactory;

public final class HarnessClient implements ClientModInitializer {
    @Override
    public void onInitializeClient() {
        boolean lucioraLoaded = LucioraHarnessBridge.isLucioraLoaded();
        VisualValidation.register(lucioraLoaded);
        BenchmarkSession.register(lucioraLoaded);
        if (!lucioraLoaded) {
            LoggerFactory.getLogger("luciora.harness").info("Vanilla reference renderer: Luciora core mod is not loaded");
        }
    }
}
