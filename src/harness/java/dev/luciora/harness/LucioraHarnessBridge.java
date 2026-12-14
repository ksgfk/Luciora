package dev.luciora.harness;

import com.google.gson.JsonObject;
import java.lang.foreign.MemorySegment;
import java.util.function.BooleanSupplier;
import java.util.function.Consumer;
import java.util.function.ObjLongConsumer;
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

    public static JsonObject previewUrp(JsonObject defaults, JsonObject changes) {
        if (!isLucioraLoaded()) throw new IllegalStateException("URP settings require Luciora");
        return LucioraCoreBridge.previewUrp(defaults, changes);
    }

    public static void openUrpSettings() {
        LucioraCoreBridge.openUrpSettings();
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

    public static void installValidationTelemetry(Consumer<Object> onPipelineSelected, BooleanSupplier sampleGpu) {
        if (isLucioraLoaded()) {
            LucioraCoreBridge.installValidationTelemetry(onPipelineSelected, sampleGpu);
        }
    }

    public static void readGpuPasses(MemorySegment record, ObjLongConsumer<String> consumer) {
        LucioraCoreBridge.readGpuPasses(record, consumer);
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
