package dev.luciora.rhi;

import com.mojang.renderpearl.api.device.BackendCreationException;
import com.mojang.renderpearl.api.device.GpuBackend;
import com.mojang.renderpearl.api.device.GpuDebugOptions;
import com.mojang.renderpearl.api.device.GpuDevice;
import dev.luciora.bridge.GraphicsBackend;
import org.lwjgl.sdl.SDLError;
import org.lwjgl.sdl.SDLInit;
import org.lwjgl.sdl.SDLProperties;
import org.lwjgl.sdl.SDLVideo;

public final class LucioraGpuBackend implements GpuBackend {
    @FunctionalInterface
    public interface DeviceFactory {
        GpuDevice open(long probeHwnd, GpuDebugOptions debug);
    }

    private final DeviceFactory factory;
    private final GraphicsBackend backend;

    public LucioraGpuBackend(GraphicsBackend backend, DeviceFactory factory) {
        this.backend = backend;
        this.factory = factory;
    }

    @Override public String getName() { return backend.displayName(); }

    @Override
    public void loadLibrary() throws BackendCreationException {
        if (SDLInit.SDL_WasInit(SDLInit.SDL_INIT_VIDEO) == 0 || !"windows".equals(SDLVideo.SDL_GetCurrentVideoDriver())) {
            throw new BackendCreationException("Luciora requires SDL Win32 video", BackendCreationException.Reason.PLATFORM_ERROR);
        }
    }

    // SDL owns video initialization. RadRay owns the graphics runtime.
    @Override public void unloadLibrary() {}

    @Override
    public long createWindow(String title, int width, int height, long flags) {
        if (backend == GraphicsBackend.VULKAN) flags |= SDLVideo.SDL_WINDOW_VULKAN;
        return SDLVideo.SDL_CreateWindow(title, width, height, flags);
    }

    static long hwnd(long window) {
        long hwnd = SDLProperties.SDL_GetPointerProperty(SDLVideo.SDL_GetWindowProperties(window), SDLVideo.SDL_PROP_WINDOW_WIN32_HWND_POINTER, 0L);
        if (hwnd == 0) throw new IllegalStateException("Missing Win32 window handle: " + SDLError.SDL_GetError());
        return hwnd;
    }

    @Override
    public GpuDevice createDevice(String applicationName, int applicationVersion, GpuDebugOptions debug) throws BackendCreationException {
        long probe = 0;
        try {
            if (backend == GraphicsBackend.VULKAN) {
                probe = createWindow(applicationName, 1, 1, SDLVideo.SDL_WINDOW_HIDDEN);
                if (probe == 0) throw new BackendCreationException("Vulkan probe: " + SDLError.SDL_GetError(), BackendCreationException.Reason.PLATFORM_ERROR);
            }
            return factory.open(probe == 0 ? 0 : hwnd(probe), debug);
        } catch (RuntimeException failure) {
            var error = new BackendCreationException(failure.getMessage(), BackendCreationException.Reason.OTHER);
            error.initCause(failure);
            throw error;
        } finally {
            if (probe != 0) SDLVideo.SDL_DestroyWindow(probe);
        }
    }
}
