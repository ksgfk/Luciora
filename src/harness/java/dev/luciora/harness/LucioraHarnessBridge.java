package dev.luciora.harness;

import java.lang.foreign.MemorySegment;
import java.util.function.Consumer;
import net.fabricmc.loader.api.FabricLoader;

/**
 * Optional runtime bridge to the Luciora core mod.
 * Keeps all core types isolated inside {@link LucioraCoreBridge} so pure vanilla reference sessions
 * never load core classes when the {@code luciora} mod is absent.
 */
public final class LucioraHarnessBridge {
    public interface BenchmarkCallbacks {
        boolean isMeasuring();
        void onMappedWrites(int writeSourceOrdinal, long bytes);
        void onPresentedFrames(long count);
        long syncWaitStart();
        void syncWaitEnd(long startedNs);
        void onBatchSubmitted(Object renderer, long sequence, long javaPrepareNs, long nativeCallNs);
    }

    private LucioraHarnessBridge() {
    }

    public static boolean isLucioraLoaded() {
        return FabricLoader.getInstance().isModLoaded("luciora");
    }

    public static boolean isModelSink(Object consumer) {
        return isLucioraLoaded() && LucioraCoreBridge.isModelSink(consumer);
    }

    public static boolean isTerrainReady() {
        return !isLucioraLoaded() || LucioraCoreBridge.isTerrainReady();
    }

    public static Object displayStatus() {
        return isLucioraLoaded() ? LucioraCoreBridge.displayStatus() : null;
    }

    public static void openHdrSettings() {
        LucioraCoreBridge.openHdrSettings();
    }

    public static String activeBackendName() {
        return isLucioraLoaded() ? LucioraCoreBridge.activeBackendName() : "vulkan";
    }

    public static Object activeNativeRenderer() {
        return isLucioraLoaded() ? LucioraCoreBridge.activeNativeRenderer() : null;
    }

    public static void installBenchmarkTelemetry(BenchmarkCallbacks callbacks) {
        if (isLucioraLoaded()) {
            LucioraCoreBridge.installBenchmarkTelemetry(callbacks);
        }
    }

    public static void installValidationTelemetry(Consumer<Object> onPipelineSelected) {
        if (isLucioraLoaded()) {
            LucioraCoreBridge.installValidationTelemetry(onPipelineSelected);
        }
    }

    public static void drainTelemetry(Object renderer, Consumer<MemorySegment> consumer) {
        if (renderer != null) {
            LucioraCoreBridge.drainTelemetry(renderer, consumer);
        }
    }

    public static void flushAndDrain(Object renderer, Consumer<MemorySegment> consumer) {
        if (renderer != null) {
            LucioraCoreBridge.flushAndDrain(renderer, consumer);
        }
    }
}
