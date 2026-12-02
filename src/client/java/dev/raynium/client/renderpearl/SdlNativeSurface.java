package dev.raynium.client.renderpearl;

import dev.raynium.bridge.NativeSurface;
import java.util.function.BooleanSupplier;
import org.lwjgl.sdl.SDLProperties;
import org.lwjgl.sdl.SDLVideo;
import org.lwjgl.system.MemoryStack;

public final class SdlNativeSurface {
    private SdlNativeSurface() {}
    public static NativeSurface resolve(long window, BooleanSupplier iconified) {
        int props = SDLVideo.SDL_GetWindowProperties(window);
        BooleanSupplier presentable = () -> {
            if (iconified.getAsBoolean() || (SDLVideo.SDL_GetWindowFlags(window) & (SDLVideo.SDL_WINDOW_HIDDEN | SDLVideo.SDL_WINDOW_MINIMIZED)) != 0)
                return false;
            try (var stack = MemoryStack.stackPush()) {
                var width = stack.mallocInt(1);
                var height = stack.mallocInt(1);
                return SDLVideo.SDL_GetWindowSizeInPixels(window, width, height) && width.get(0) > 0 && height.get(0) > 0;
            }
        };
        String driver = SDLVideo.SDL_GetCurrentVideoDriver();
        return switch (driver) {
            case "windows" -> new NativeSurface(NativeSurface.Type.WIN32, 0,
                                                SDLProperties.SDL_GetPointerProperty(props, SDLVideo.SDL_PROP_WINDOW_WIN32_HWND_POINTER, 0), presentable);
            case "wayland" -> new NativeSurface(NativeSurface.Type.WAYLAND,
                                                SDLProperties.SDL_GetPointerProperty(props, SDLVideo.SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, 0),
                                                SDLProperties.SDL_GetPointerProperty(props, SDLVideo.SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, 0), presentable);
            case "x11" -> new NativeSurface(NativeSurface.Type.XLIB, SDLProperties.SDL_GetPointerProperty(props, SDLVideo.SDL_PROP_WINDOW_X11_DISPLAY_POINTER, 0),
                                            SDLProperties.SDL_GetNumberProperty(props, SDLVideo.SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0), presentable);
            case null, default -> throw new IllegalArgumentException("Unsupported SDL video driver: " + driver);
        };
    }
}
