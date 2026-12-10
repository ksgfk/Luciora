package dev.luciora.harness;

import com.mojang.blaze3d.systems.RenderSystem;
import dev.luciora.bridge.NativeRenderer;
import dev.luciora.client.gui.HdrSettingsScreen;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.terrain.TerrainCapture;
import dev.luciora.client.world.ModelFastTrack;
import dev.luciora.diagnostics.LucioraTelemetry;
import java.lang.foreign.MemorySegment;
import java.util.function.Consumer;
import net.minecraft.client.Minecraft;

/** Loaded exclusively when the Luciora core mod is present on the classpath. */
final class LucioraCoreBridge {
    private LucioraCoreBridge() {
    }

    static boolean isModelSink(Object consumer) {
        return consumer instanceof ModelFastTrack.ModelSink;
    }

    static boolean isTerrainReady() {
        return TerrainCapture.active();
    }

    static Object displayStatus() {
        return RenderSystem.getDevice() instanceof LucioraGpuDevice device ? device.nativeRenderer().displayStatus() : null;
    }

    static void openHdrSettings() {
        var client = Minecraft.getInstance();
        client.gui.setScreen(new HdrSettingsScreen(client.gui.screen(), (LucioraGpuDevice)RenderSystem.getDevice()));
    }

    static String activeBackendName() {
        var device = RenderSystem.getDevice();
        if (device instanceof LucioraGpuDevice luciora) {
            return luciora.backend().propertyValue();
        }
        return device.getDeviceInfo().backendName();
    }

    static Object activeNativeRenderer() {
        var device = RenderSystem.getDevice();
        return device instanceof LucioraGpuDevice luciora ? luciora.nativeRenderer() : null;
    }

    static void installBenchmarkTelemetry(LucioraHarnessBridge.BenchmarkCallbacks callbacks) {
        LucioraTelemetry.setListener(new LucioraTelemetry.TelemetryListener() {
            @Override
            public boolean isMeasuring() {
                return callbacks.isMeasuring();
            }

            @Override
            public void onMappedWrites(int writeSourceOrdinal, long bytes) {
                callbacks.onMappedWrites(writeSourceOrdinal, bytes);
            }

            @Override
            public void onPresentedFrames(long count) {
                callbacks.onPresentedFrames(count);
            }

            @Override
            public long syncWaitStart() {
                return callbacks.syncWaitStart();
            }

            @Override
            public void syncWaitEnd(long startedNs) {
                callbacks.syncWaitEnd(startedNs);
            }

            @Override
            public void onBatchSubmitted(Object renderer, long sequence, long javaPrepareNs, long nativeCallNs) {
                callbacks.onBatchSubmitted(renderer, sequence, javaPrepareNs, nativeCallNs);
            }
        });
    }

    static void installValidationTelemetry(Consumer<Object> onPipelineSelected) {
        LucioraTelemetry.setListener(new LucioraTelemetry.TelemetryListener() {
            @Override
            public void onPipelineSelected(Object renderPipeline) {
                onPipelineSelected.accept(renderPipeline);
            }
        });
    }

    static void drainTelemetry(Object rendererObject, Consumer<MemorySegment> consumer) {
        ((NativeRenderer)rendererObject).drainTelemetry(consumer);
    }

    static void flushAndDrain(Object rendererObject, Consumer<MemorySegment> consumer) {
        var renderer = (NativeRenderer)rendererObject;
        if (renderer.isClosed()) {
            return;
        }
        Throwable failure = null;
        try {
            if (renderer.isPoisoned()) {
                throw new IllegalStateException("Renderer is terminal");
            }
            renderer.flush();
        } catch (Throwable flushFailure) {
            failure = flushFailure;
        }
        try {
            renderer.drainTelemetry(consumer);
        } catch (Throwable drainFailure) {
            if (failure == null) {
                failure = drainFailure;
            } else if (failure != drainFailure) {
                failure.addSuppressed(drainFailure);
            }
        }
        if (failure instanceof Error error) {
            throw error;
        }
        if (failure instanceof RuntimeException runtime) {
            throw runtime;
        }
        if (failure != null) {
            throw new IllegalStateException("Benchmark renderer flush failed", failure);
        }
    }
}
