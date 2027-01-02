package dev.luciora.rhi;

import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.device.GpuSurface;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.bridge.NativeRuntime;
import dev.luciora.latency.LatencyController;
import java.util.List;
import java.util.Optional;
import java.util.function.BooleanSupplier;

public final class LucioraGpuSurface implements GpuSurface {
    private static final List<PresentMode> VULKAN_MODES = List.of(PresentMode.IMMEDIATE, PresentMode.MAILBOX, PresentMode.FIFO);
    private static final List<PresentMode> DXGI_MODES = List.of(PresentMode.IMMEDIATE, PresentMode.FIFO);
    private final NativeRuntime runtime;
    private final LatencyController reflex;
    private final BooleanSupplier iconified;
    private final boolean dxgi;
    private long handle;
    private Configuration configuration;
    private boolean forceRecreate;

    public LucioraGpuSurface(NativeRuntime runtime, LatencyController reflex, long hwnd, BooleanSupplier iconified, boolean dxgi) {
        this.runtime = runtime;
        this.reflex = reflex;
        this.iconified = iconified;
        this.dxgi = dxgi;
        handle = runtime.surface().createSurface(hwnd);
        try {
            if (reflex.canAttach()) reflex.attach(handle);
        } catch (RuntimeException failure) {
            runtime.surface().destroySurface(handle);
            throw failure;
        }
    }

    public long surfaceHandle() { return handle; }
    public boolean isIconified() { return iconified.getAsBoolean(); }
    public void notifyHidden() { runtime.surface().notifyHidden(handle); }

    public void updateConfiguration(int width, int height, boolean vsync, boolean invalidated) {
        var mode = vsync ? PresentMode.FIFO : PresentMode.IMMEDIATE;
        if (configuration == null || configuration.width() != width || configuration.height() != height || configuration.presentMode() != mode) {
            configure(new Configuration(width, height, mode));
        } else if (invalidated) {
            // A display change can invalidate a swapchain without changing its extent.
            forceRecreate = true;
        }
    }

    public boolean forceRecreate() { return forceRecreate; }
    public void submitted() { forceRecreate = false; }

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
            runtime.surface().destroySurface(handle);
            handle = 0;
        }
    }
}
