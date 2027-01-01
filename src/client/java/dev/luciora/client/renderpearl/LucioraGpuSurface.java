package dev.luciora.client.renderpearl;

import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.device.GpuSurface;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.bridge.LatencyDriver.Pacing;
import dev.luciora.bridge.RuntimeBridge;
import dev.luciora.bridge.RuntimeLayouts.PresentResult;
import dev.luciora.client.reflex.ReflexController;
import java.util.List;
import java.util.Optional;
import java.util.function.BooleanSupplier;

public final class LucioraGpuSurface implements GpuSurface {
    private static final List<PresentMode> VULKAN_MODES = List.of(PresentMode.IMMEDIATE, PresentMode.MAILBOX, PresentMode.FIFO);
    private static final List<PresentMode> DXGI_MODES = List.of(PresentMode.IMMEDIATE, PresentMode.FIFO);
    private final RuntimeBridge runtime;
    private final ReflexController reflex;
    private final BooleanSupplier iconified;
    private final boolean dxgi;
    private long handle;
    private Configuration configuration;
    private boolean forceRecreate;

    public LucioraGpuSurface(RuntimeBridge runtime, ReflexController reflex, long hwnd, BooleanSupplier iconified, boolean dxgi) {
        this.runtime = runtime;
        this.reflex = reflex;
        this.iconified = iconified;
        this.dxgi = dxgi;
        handle = runtime.createSurface(hwnd);
        try {
            if (reflex.canAttach()) reflex.attach(handle);
        } catch (RuntimeException failure) {
            runtime.destroySurface(handle);
            throw failure;
        }
    }

    public long surfaceHandle() { return handle; }
    public boolean isIconified() { return iconified.getAsBoolean(); }
    public void notifyHidden() { runtime.notifyHidden(handle); }

    public void updateConfiguration(int width, int height, boolean vsync, boolean invalidated) {
        var mode = vsync ? PresentMode.FIFO : PresentMode.IMMEDIATE;
        if (configuration == null || configuration.width() != width || configuration.height() != height || configuration.presentMode() != mode) {
            configure(new Configuration(width, height, mode));
        } else if (invalidated) {
            // A display change can invalidate a swapchain without changing its extent.
            forceRecreate = true;
        }
    }

    public PresentResult presentClear(long frameId, Pacing pacing, int width, int height, float r, float g, float b, float a) {
        var result = runtime.present(handle, frameId, pacing, width, height, r, g, b, a, forceRecreate);
        forceRecreate = false;
        return result;
    }

    @Override public boolean isDXGI() { return dxgi; }
    @Override public void configure(Configuration config) { configuration = config; }
    @Override public Optional<Configuration> currentConfiguration() { return Optional.ofNullable(configuration); }
    @Override public List<PresentMode> supportedPresentModes() { return dxgi ? DXGI_MODES : VULKAN_MODES; }
    @Override public boolean isSuboptimal() { return false; }
    @Override public boolean isAcquired() { return false; }
    @Override public void acquireNextTexture() {}
    @Override public void blitFromTexture(CommandEncoder encoder, GpuTextureView view) {}
    @Override public void present() {}

    @Override
    public void close() {
        if (handle == 0) return;
        try {
            reflex.detach(handle);
        } finally {
            runtime.destroySurface(handle);
            handle = 0;
        }
    }
}
