package dev.luciora.client;

import com.mojang.renderpearl.api.device.GpuDebugOptions;
import dev.luciora.bridge.LatencyDriver;
import dev.luciora.bridge.RuntimeBridge;
import dev.luciora.bridge.RuntimeLayouts.RuntimeFlag;
import dev.luciora.client.config.LucioraConfig;
import dev.luciora.client.reflex.ReflexController;
import dev.luciora.client.renderpearl.LucioraForwardingGpuDevice;
import dev.luciora.client.renderpearl.LucioraGpuSurface;
import java.io.IOException;
import java.nio.file.Path;
import java.security.NoSuchAlgorithmException;
import java.util.EnumSet;
import java.util.Objects;
import java.util.function.BooleanSupplier;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

public final class LucioraClient {
    private static final Logger LOGGER = LoggerFactory.getLogger("Luciora");
    private final LucioraConfig config;
    private final Path nativeCacheDir;
    private final ReflexController reflex;
    private LucioraForwardingGpuDevice owner;
    private RuntimeBridge runtime;

    public LucioraClient(LucioraConfig config, Path nativeCacheDir) {
        this.config = Objects.requireNonNull(config, "config");
        this.nativeCacheDir = Objects.requireNonNull(nativeCacheDir, "nativeCacheDir");
        this.reflex = new ReflexController(config);
    }

    public LucioraConfig config() { return config; }
    public ReflexController reflex() { return reflex; }

    public LucioraForwardingGpuDevice openRuntime(long probeHwnd, GpuDebugOptions debug) {
        if (runtime != null) throw new IllegalStateException("Graphics runtime already open");
        var backend = config.graphics().active();
        var flags = EnumSet.noneOf(RuntimeFlag.class);
        if (Boolean.getBoolean("luciora.validation") || debug.useValidationLayers()) flags.add(RuntimeFlag.VALIDATION);
        if (config.reflex().startupPcl()) flags.add(RuntimeFlag.PCL_STATS);
        try {
            runtime = new RuntimeBridge(nativeCacheDir);
            var info = runtime.open(probeHwnd, flags, backend);
            owner = new LucioraForwardingGpuDevice(this, info, flags.contains(RuntimeFlag.VALIDATION));
            if (info.lowLatencySupported()) reflex.onDeviceReady(runtime);
            else reflex.onDeviceUnsupported(runtime);
            LOGGER.info("RadRay {}: {}, {} MiB local memory, Reflex: {}", backend.displayName(), info.gpuName(), info.deviceLocalBytes() >> 20, info.lowLatencySupported());
            return owner;
        } catch (IOException | NoSuchAlgorithmException | RuntimeException | LinkageError failure) {
            reflex.onRuntimeUnavailable(LatencyDriver.ERROR);
            if (runtime != null) runtime.close();
            runtime = null;
            owner = null;
            throw new IllegalStateException("Failed to start Luciora " + backend.displayName(), failure);
        }
    }

    public LucioraGpuSurface createSurface(LucioraForwardingGpuDevice device, long hwnd, BooleanSupplier iconified) {
        if (owner != device || runtime == null) throw new IllegalStateException("Device closed");
        return new LucioraGpuSurface(runtime, reflex, hwnd, iconified, config.graphics().active().usesDxgi());
    }

    public void closeDevice(LucioraForwardingGpuDevice device) {
        if (owner != device) return;
        try (RuntimeBridge current = runtime) {
            reflex.onDeviceClosing();
        } finally {
            owner = null;
            runtime = null;
            reflex.awaitPendingWork();
        }
        LOGGER.info("Released RadRay {} device", config.graphics().active().displayName());
    }
}
