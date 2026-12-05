package dev.raynium.client.renderpearl;

import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.device.GpuSurface;
import com.mojang.renderpearl.api.device.SurfaceException;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import com.mojang.renderpearl.backend.api.CommandEncoderBackend;
import com.mojang.renderpearl.backend.api.GpuSurfaceBackend;
import com.mojang.renderpearl.frontend.FrontendCommandEncoder;
import dev.raynium.bridge.NativeRenderer.SurfaceState;
import dev.raynium.bridge.NativeTexture;
import java.util.Collection;
import java.util.List;
import java.util.Optional;
import java.util.function.BooleanSupplier;
import org.lwjgl.sdl.SDLEvents;
import org.lwjgl.sdl.SDLVideo;

final class RayniumWindowSurface implements GpuSurface, GpuSurfaceBackend {
    private static final List<PresentMode> MODES = List.of(PresentMode.FIFO, PresentMode.IMMEDIATE, PresentMode.MAILBOX);
    private final RayniumGpuDeviceBackend device;
    private final SdlNativeSurface window;
    private Configuration config;
    private SurfaceState configuredState, state;
    private boolean acquired, blitted, submittedBlit, closed, needsSync, recreate;

    RayniumWindowSurface(RayniumGpuDeviceBackend device, long handle, BooleanSupplier iconified) {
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
        int flags = SurfaceState.VISIBLE | device.latency.surfaceFlags | switch (config.presentMode()) {
            case FIFO -> SurfaceState.VSYNC;
            case IMMEDIATE -> SurfaceState.ALLOW_TEARING;
            default -> 0;
        };
        configuredState = new SurfaceState(config.width(), config.height(), flags, device.backBufferCount);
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
    public boolean isSuboptimal() {
        return false;
    }
    @Override
    public boolean isAcquired() {
        return acquired;
    }

    void paceBeforeInput() {
        if (!closed && configuredState != null && configuredState.requestsPacing() && window.isPresentable())
            device.renderer.waitPacing(configuredState, 100_000_000L);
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
        int options = configuredState.flags() | (recreate ? SurfaceState.RECREATE : 0);
        if (state == null || state.width() != size.width() || state.height() != size.height() || state.flags() != options)
            state = new SurfaceState(size.width(), size.height(), options, configuredState.backBufferCount());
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
        if (encoder != device.encoder || view.isClosed() || !(view.texture() instanceof NativeTexture texture) ||
            !texture.getFormat().hasColorAspect() || texture.getDepthOrLayers() != 1 || (texture.usage() & GpuTexture.USAGE_COPY_SRC) == 0)
            throw new IllegalArgumentException("Invalid surface blit source");
        device.encoder.tape().blitToSurface(texture, view.baseMipLevel(), state, this::onBlitEnqueued);
        blitted = true;
    }

    private void onBlitEnqueued() {
        submittedBlit = true;
        recreate = false;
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
        if (window.isWayland() && window.matchesWindow(handle))
            needsSync = true;
    }

    void onWindowEvent(long handle, int type) {
        if (type == SDLEvents.SDL_EVENT_WINDOW_HIDDEN || type == SDLEvents.SDL_EVENT_WINDOW_SHOWN ||
            type == SDLEvents.SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED)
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
