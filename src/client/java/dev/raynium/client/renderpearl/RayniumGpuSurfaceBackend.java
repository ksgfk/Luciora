package dev.raynium.client.renderpearl;

import com.mojang.renderpearl.api.device.GpuSurface;
import com.mojang.renderpearl.api.device.SurfaceException;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import com.mojang.renderpearl.backend.api.CommandEncoderBackend;
import com.mojang.renderpearl.backend.api.GpuSurfaceBackend;
import com.mojang.renderpearl.frontend.FrontendGpuSurface;
import dev.raynium.bridge.NativeRenderer;
import dev.raynium.bridge.NativeSurface;
import dev.raynium.bridge.NativeSwapchain;
import dev.raynium.bridge.NativeTexture;
import java.util.Collection;
import java.util.List;
import java.util.function.BooleanSupplier;
import org.lwjgl.sdl.SDLEvents;
import org.lwjgl.sdl.SDLVideo;

final class RayniumGpuSurfaceBackend implements GpuSurfaceBackend {
    private final RayniumGpuDeviceBackend device;
    private final NativeRenderer renderer;
    private final SdlNativeSurface surface;
    private final NativeSurface handles;
    private final FrontendGpuSurface frontend = new FrontendGpuSurface(this) {
        @Override
        public void acquireNextTexture() throws SurfaceException {
            if (prepareAcquisition())
                super.acquireNextTexture();
        }
    };
    private NativeSwapchain swapchain;
    private GpuSurface.Configuration requested;
    private SdlNativeSurface.PixelSize configuredSize;
    private boolean needsReconfigure, needsWindowSync, configurationDeferred, closed, submittedBlit;

    RayniumGpuSurfaceBackend(RayniumGpuDeviceBackend device, long window, BooleanSupplier iconified) {
        this.device = device;
        renderer = device.renderer;
        surface = SdlNativeSurface.resolve(window, iconified);
        needsWindowSync = surface.isWayland();
        var borrowed = surface.nativeSurface();
        handles = new NativeSurface(borrowed.type(), borrowed.display(), borrowed.window(), this::canSubmitPresentation);
    }
    FrontendGpuSurface frontend() {
        return frontend;
    }
    @Override
    public void configure(GpuSurface.Configuration configuration) throws SurfaceException {
        if (closed || configuration.width() <= 0 || configuration.height() <= 0)
            throw new SurfaceException("Invalid surface configuration");
        requested = configuration;
        invalidateConfiguration();
        var size = sampleSurface();
        if (size != null) {
            applyConfiguration(size);
            configurationDeferred = needsReconfigure;
        }
    }

    private void applyConfiguration(SdlNativeSurface.PixelSize size) {
        if (needsWindowSync) {
            renderer.drainSurface();
            if (!surface.syncWindow())
                return;
            size = sampleSurface();
            if (size == null)
                return;
        }
        var mode = requested.presentMode() == GpuSurface.PresentMode.FIFO ? NativeSwapchain.PresentMode.FIFO : NativeSwapchain.PresentMode.IMMEDIATE;
        try {
            if (swapchain == null) {
                swapchain = renderer.createSwapchain(handles, size.width(), size.height(), mode);
                device.activeSurface = this;
                renderer.onSurface(this::releaseAcquisition, this::recover);
            } else
                swapchain.resize(size.width(), size.height(), mode);
        } catch (IllegalStateException failed) {
            if (renderer.isPoisoned())
                throw failed;
            return;
        }
        needsWindowSync = false;
        configuredSize = size;
        needsReconfigure = false;
    }

    private SdlNativeSurface.PixelSize sampleSurface() {
        long flags = surface.flags();
        if (surface.isWayland() && (flags & SDLVideo.SDL_WINDOW_HIDDEN) != 0)
            needsWindowSync = true;
        var size = surface.presentableSize(flags);
        if (size == null || !size.equals(configuredSize))
            needsReconfigure = true;
        return size;
    }

    private boolean canSubmitPresentation() {
        return sampleSurface() != null && !needsReconfigure;
    }

    private void invalidateConfiguration() {
        needsReconfigure = true;
        configurationDeferred = false;
    }

    void windowModeChanging(long window) {
        if (surface.matchesWindow(window) && surface.isWayland())
            invalidateConfiguration();
    }

    void onWindowEvent(long window, int type) {
        if (!surface.matchesWindow(window))
            return;
        switch (type) {
            case SDLEvents.SDL_EVENT_WINDOW_HIDDEN, SDLEvents.SDL_EVENT_WINDOW_SHOWN -> {
                needsWindowSync = surface.isWayland();
                invalidateConfiguration();
            }
            case SDLEvents.SDL_EVENT_WINDOW_MINIMIZED, SDLEvents.SDL_EVENT_WINDOW_OCCLUDED -> invalidateConfiguration();
            case SDLEvents.SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED -> {
                if (surface.isWayland())
                    invalidateConfiguration();
            }
        }
    }
    @Override
    public Collection<GpuSurface.PresentMode> supportedPresentModes() {
        return List.of(GpuSurface.PresentMode.FIFO, GpuSurface.PresentMode.IMMEDIATE);
    }
    private void releaseAcquisition() {
        frontend.hasImageAcquired = false;
        frontend.hasBlittedTexture = false;
        submittedBlit = false;
    }
    @Override
    public boolean isSuboptimal() {
        if (closed || requested == null)
            return false;
        renderer.pollCompleted();
        return sampleSurface() != null && needsReconfigure;
    }
    private boolean prepareAcquisition() throws SurfaceException {
        if (closed)
            throw new SurfaceException("Surface is closed");
        if (frontend.isAcquired() || requested == null)
            return true;
        boolean deferred = configurationDeferred;
        configurationDeferred = false;
        renderer.pollCompleted();
        var size = sampleSurface();
        if (size == null)
            return false;
        if (needsReconfigure && !deferred)
            applyConfiguration(size);
        return !needsReconfigure;
    }

    @Override
    public void acquireNextTexture() {
        submittedBlit = false;
    }
    @Override
    public void blitFromTexture(CommandEncoderBackend encoder, GpuTextureView view) {
        if (!(encoder instanceof RayniumCommandEncoderBackend backend) || !(view.texture() instanceof NativeTexture texture) || view.isClosed())
            throw new IllegalArgumentException("Invalid surface blit source");
        backend.tape().blitToSurface(texture, view.baseMipLevel(), swapchain, ignored -> submittedBlit = true);
    }
    private void recover(int outcome) {
        switch (outcome) {
            case 0, 1 -> {
            }
            case 2, 4, 5 -> needsReconfigure = true;
            default -> throw new IllegalStateException("Unexpected surface presentation result " + outcome);
        }
    }
    @Override
    public void present() {
        if (!submittedBlit)
            throw new IllegalStateException("Blit batch has not submitted");
        submittedBlit = false;
    }
    @Override
    public void close() {
        if (closed)
            return;
        if (swapchain == null) {
            closed = true;
            return;
        }
        try {
            renderer.drainSurface();
        } finally {
            swapchain.close();
            renderer.onSurface(null, null);
            device.activeSurface = null;
            closed = true;
        }
    }
}
