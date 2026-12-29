package dev.luciora.client.renderpearl;

import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.device.GpuSurface;
import com.mojang.renderpearl.api.device.SurfaceException;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import com.mojang.renderpearl.backend.api.CommandEncoderBackend;
import com.mojang.renderpearl.backend.api.GpuSurfaceBackend;
import com.mojang.renderpearl.frontend.FrontendCommandEncoder;
import dev.luciora.client.rhi.NativeRenderer.SurfaceState;
import dev.luciora.client.rhi.NativeTexture;
import java.util.Collection;
import java.util.List;
import java.util.Optional;
import java.util.function.BooleanSupplier;
import org.lwjgl.sdl.SDLEvents;
import org.lwjgl.sdl.SDLVideo;

final class LucioraWindowSurface implements GpuSurface, GpuSurfaceBackend {
    private static final List<PresentMode> MODES = List.of(PresentMode.FIFO, PresentMode.IMMEDIATE, PresentMode.MAILBOX);
    private final LucioraGpuDeviceBackend device;
    private final SdlNativeSurface window;
    private Configuration config;
    private SurfaceState configuredState, pacingState, state;
    private boolean displayChanged;
    private boolean slept;
    private boolean acquired, blitted, submittedBlit, closed, needsSync, recreate;

    LucioraWindowSurface(LucioraGpuDeviceBackend device, long handle, BooleanSupplier iconified) {
        this.device = device;
        window = SdlNativeSurface.resolve(handle, iconified);
        needsSync = window.isWayland();
    }

    @Override
    public void configure(Configuration configuration) throws SurfaceException {
        if (closed || acquired || configuration.width() <= 0 || configuration.height() <= 0 || !MODES.contains(configuration.presentMode()))
            throw new SurfaceException("Invalid window surface configuration");
        device.renderer.checkOpen();
        if (config == null) {
            device.renderer.attachSurface(window.nativeSurface(), this::releaseAcquisition);
            device.activeSurface = this;
        }
        config = configuration;
        updatePresentationPolicy();
    }

    void updatePresentationPolicy() {
        if (config == null)
            return;
        int flags = SurfaceState.VISIBLE | device.latency.surfaceFlags | switch (config.presentMode()) {
            case FIFO -> SurfaceState.VSYNC;
            case IMMEDIATE -> SurfaceState.ALLOW_TEARING;
            default -> 0;
        };
        configuredState = new SurfaceState(config.width(), config.height(), flags, device.backBufferCount);
        pacingState = configuredState;
    }

    void recreateForPresentationChange() {
        recreate = true;
        updatePresentationPolicy();
    }

    @Override
    public Optional<Configuration> currentConfiguration() {
        return Optional.ofNullable(config);
    }
    @Override
    public Collection<PresentMode> supportedPresentModes() {
        return MODES;
    }
    @Override
    public boolean isDXGI() {
        return device.info.features().dxgiSurface();
    }
    @Override
    public boolean isSuboptimal() {
        return false;
    }
    @Override
    public boolean isAcquired() {
        return acquired;
    }

    void paceBeforeInput(int fps, boolean throttled) {
        slept = false;
        if (closed || configuredState == null || !configuredState.requestsPacing() || !window.isPresentable())
            return;
        int flags = configuredState.flags();
        int interval = 0;
        if ((flags & (SurfaceState.REFLEX | SurfaceState.REFLEX_BOOST)) != 0) {
            if (fps > 0 && fps < 260)
                interval = Math.ceilDiv(1_000_000, fps);
            if (throttled && (flags & SurfaceState.REFLEX_BOOST) != 0)
                flags = (flags & ~SurfaceState.REFLEX_BOOST) | SurfaceState.REFLEX;
        }
        if (flags != pacingState.flags() || interval != pacingState.minimumIntervalUs())
            pacingState = new SurfaceState(configuredState.width(), configuredState.height(), flags, device.backBufferCount, interval);
        slept = device.renderer.waitPacing(pacingState, Math.max(100_000_000L, 2_000L * interval));
    }

    boolean reflexSlept() {
        return slept && !closed && window.isPresentable();
    }

    @Override
    public void acquireNextTexture() throws SurfaceException {
        if (closed || config == null)
            throw new SurfaceException("Window surface is closed or unconfigured");
        if (acquired)
            throw new IllegalStateException("Window image already acquired");
        device.renderer.checkOpen();
        long flags = window.flags();
        if (window.isWayland() && (flags & SDLVideo.SDL_WINDOW_HIDDEN) != 0)
            needsSync = true;
        var size = window.presentableSize(flags);
        if (size == null) {
            device.encoder.tape().markWindowHidden();
            return;
        }
        if (needsSync) {
            if (!window.syncWindow())
                return;
            size = window.presentableSize(window.flags());
            if (size == null) {
                device.encoder.tape().markWindowHidden();
                return;
            }
            needsSync = false;
            recreate = true;
        }
        int options = pacingState.flags() | (recreate ? SurfaceState.RECREATE : 0) | (displayChanged ? SurfaceState.DISPLAY_CHANGED : 0);
        if (state == null || state.width() != size.width() || state.height() != size.height() || state.flags() != options || state.backBufferCount() != device.backBufferCount || state.minimumIntervalUs() != pacingState.minimumIntervalUs())
            state = new SurfaceState(size.width(), size.height(), options, device.backBufferCount, pacingState.minimumIntervalUs());
        acquired = true;
    }

    @Override
    public void blitFromTexture(CommandEncoder encoder, GpuTextureView view) {
        if (!(encoder instanceof FrontendCommandEncoder frontend) || frontend.backend() != device.encoder)
            throw new IllegalArgumentException("Window blit requires this device's command encoder");
        if (frontend.isInRenderPass())
            throw new IllegalStateException("Close the render pass before blitting");
        blitFromTexture(frontend.backend(), view);
    }

    @Override
    public void blitFromTexture(CommandEncoderBackend encoder, GpuTextureView view) {
        if (!acquired || blitted)
            throw new IllegalStateException("Window image is unavailable or already blitted");
        if (encoder != device.encoder || view.isClosed() || !(view.texture() instanceof NativeTexture texture) || !texture.getFormat().hasColorAspect() || texture.getDepthOrLayers() != 1 || (texture.usage() & GpuTexture.USAGE_COPY_SRC) == 0)
            throw new IllegalArgumentException("Invalid surface blit source");
        device.encoder.tape().blitToSurface(texture, view.baseMipLevel(), state, this::onBlitEnqueued);
        blitted = true;
    }

    private void onBlitEnqueued() {
        submittedBlit = true;
        recreate = false;
        displayChanged = false;
    }

    private void releaseAcquisition() {
        acquired = blitted = submittedBlit = false;
    }

    @Override
    public void present() {
        if (!acquired || !blitted || !submittedBlit)
            throw new IllegalStateException("Blit batch has not submitted");
        releaseAcquisition();
    }

    void windowModeChanging(long handle) {
        if (window.matchesWindow(handle)) {
            displayChanged = true;
            if (window.isWayland())
                needsSync = true;
        }
    }

    void onWindowEvent(long handle, int type) {
        if (window.matchesWindow(handle) && (type == SDLEvents.SDL_EVENT_WINDOW_HDR_STATE_CHANGED || type == SDLEvents.SDL_EVENT_WINDOW_DISPLAY_CHANGED))
            displayChanged = true;
        if (type == SDLEvents.SDL_EVENT_WINDOW_HIDDEN || type == SDLEvents.SDL_EVENT_WINDOW_SHOWN || type == SDLEvents.SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED)
            windowModeChanging(handle);
    }

    void windowClosing(long handle) {
        if (window.matchesWindow(handle)) {
            if (blitted && !submittedBlit)
                device.encoder.tape().cancelWindowBlit();
            releaseAcquisition();
            close();
        }
    }

    @Override
    public void close() {
        if (closed)
            return;
        if (device.renderer.isPoisoned())
            releaseAcquisition();
        if (acquired)
            throw new IllegalStateException("Cannot close an acquired window surface");
        if (device.activeSurface == this) {
            device.renderer.detachSurface();
            device.activeSurface = null;
        }
        closed = true;
    }
}
