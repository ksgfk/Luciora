package dev.luciora.render;

import com.mojang.renderpearl.api.device.GpuBackend;
import com.mojang.renderpearl.api.device.GpuDebugOptions;
import dev.luciora.bridge.GraphicsBackend;
import dev.luciora.bridge.LatencyDriver;
import dev.luciora.bridge.NativeRuntime;
import dev.luciora.bridge.RuntimeLayouts.RuntimeFlag;
import dev.luciora.config.LucioraConfig;
import dev.luciora.latency.LatencyController;
import dev.luciora.render.atlas.AtlasUploader;
import dev.luciora.rhi.LucioraForwardingGpuDevice;
import dev.luciora.rhi.LucioraGpuBackend;
import java.io.IOException;
import java.nio.file.Path;
import java.security.NoSuchAlgorithmException;
import java.util.EnumSet;
import java.util.Objects;
import net.minecraft.client.Minecraft;
import org.lwjgl.sdl.SDLEvents;
import org.lwjgl.sdl.SDLMouse;
import org.lwjgl.sdl.SDL_Event;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

public final class LucioraRenderSession {
    private static final Logger LOGGER = LoggerFactory.getLogger("Luciora");
    private final LucioraConfig config;
    private final GraphicsBackend backend;
    private final Path nativeCacheDir;
    private final LatencyController latency;
    private LucioraForwardingGpuDevice owner;
    private NativeRuntime runtime;
    private FrameOrchestrator frames;
    private AtlasUploader atlas;

    public LucioraRenderSession(LucioraConfig config, Path nativeCacheDir) {
        this.config = Objects.requireNonNull(config, "config");
        this.backend = config.graphics().requireRuntime();
        this.nativeCacheDir = Objects.requireNonNull(nativeCacheDir, "nativeCacheDir");
        this.latency = new LatencyController(config);
    }

    public LatencyController latency() { return latency; }

    public FrameOrchestrator frames() {
        if (frames == null) throw new IllegalStateException("Device closed");
        return frames;
    }

    public AtlasUploader atlas() {
        if (atlas == null) throw new IllegalStateException("Device closed");
        return atlas;
    }

    public GpuBackend[] backends() {
        return new GpuBackend[]{new LucioraGpuBackend(backend, this::openRuntime)};
    }

    public void poll(Minecraft mc, boolean normal) {
        if (frames != null) frames.poll(mc, normal);
    }

    public void mouseButton(SDL_Event event) {
        if (event.type() == SDLEvents.SDL_EVENT_MOUSE_BUTTON_DOWN && event.button().button() == SDLMouse.SDL_BUTTON_LEFT) latency.click();
    }

    private LucioraForwardingGpuDevice openRuntime(long probeHwnd, GpuDebugOptions debug) {
        if (runtime != null) throw new IllegalStateException("Graphics runtime already open");
        var flags = EnumSet.noneOf(RuntimeFlag.class);
        if (Boolean.getBoolean("luciora.validation") || debug.useValidationLayers()) flags.add(RuntimeFlag.VALIDATION);
        if (config.reflex().startupPcl()) flags.add(RuntimeFlag.PCL_STATS);
        try {
            runtime = new NativeRuntime(nativeCacheDir);
            var info = runtime.open(probeHwnd, flags, backend);
            owner = new LucioraForwardingGpuDevice(backend, info, flags.contains(RuntimeFlag.VALIDATION), runtime, latency, this::closeDevice);
            if (info.lowLatencySupported()) latency.onDeviceReady(runtime.surface());
            else latency.onDeviceUnsupported(runtime.surface());
            atlas = new AtlasUploader(runtime.atlas());
            frames = new FrameOrchestrator(runtime, latency);
            LOGGER.info("RadRay {}: {}, {} MiB local memory, Reflex: {}", backend.displayName(), info.gpuName(), info.deviceLocalBytes() >> 20, info.lowLatencySupported());
            return owner;
        } catch (IOException | NoSuchAlgorithmException | RuntimeException | LinkageError failure) {
            closeResources();
            latency.onRuntimeUnavailable(LatencyDriver.ERROR);
            throw new IllegalStateException("Failed to start Luciora " + backend.displayName(), failure);
        }
    }

    private void closeDevice(LucioraForwardingGpuDevice device) {
        if (owner != device) return;
        closeResources();
        LOGGER.info("Released RadRay {} device", backend.displayName());
    }

    private void closeResources() {
        try (var device = runtime; var orchestrator = frames) {
            latency.onDeviceClosing();
        } finally {
            owner = null;
            runtime = null;
            frames = null;
            atlas = null;
        }
    }
}
