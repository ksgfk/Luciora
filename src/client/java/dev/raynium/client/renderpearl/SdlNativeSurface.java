package dev.raynium.client.renderpearl;

import dev.raynium.bridge.NativeSurface;
import java.util.function.BooleanSupplier;
import org.lwjgl.sdl.SDLProperties;
import org.lwjgl.sdl.SDLVideo;
import org.lwjgl.system.MemoryStack;

public final class SdlNativeSurface {
    public record PixelSize(int width, int height) {}

    private static final long UNPRESENTABLE = SDLVideo.SDL_WINDOW_HIDDEN | SDLVideo.SDL_WINDOW_MINIMIZED | SDLVideo.SDL_WINDOW_OCCLUDED;
    private final long window;
    private final BooleanSupplier iconified;
    private final NativeSurface nativeSurface;

    private SdlNativeSurface(long window, BooleanSupplier iconified, String driver, int props) {
        this.window = window;
        this.iconified = iconified;
        nativeSurface = switch (driver) {
            case "windows" -> new NativeSurface(NativeSurface.Type.WIN32, 0,
                                                SDLProperties.SDL_GetPointerProperty(props, SDLVideo.SDL_PROP_WINDOW_WIN32_HWND_POINTER, 0), this::isPresentable);
            case "wayland" -> new NativeSurface(NativeSurface.Type.WAYLAND,
                                                SDLProperties.SDL_GetPointerProperty(props, SDLVideo.SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, 0),
                                                SDLProperties.SDL_GetPointerProperty(props, SDLVideo.SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, 0), this::isPresentable);
            case "x11" -> new NativeSurface(NativeSurface.Type.XLIB, SDLProperties.SDL_GetPointerProperty(props, SDLVideo.SDL_PROP_WINDOW_X11_DISPLAY_POINTER, 0),
                                            SDLProperties.SDL_GetNumberProperty(props, SDLVideo.SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0), this::isPresentable);
            case null, default -> throw new IllegalArgumentException("Unsupported SDL video driver: " + driver);
        };
    }

    public static SdlNativeSurface resolve(long window, BooleanSupplier iconified) {
        return new SdlNativeSurface(window, iconified, SDLVideo.SDL_GetCurrentVideoDriver(), SDLVideo.SDL_GetWindowProperties(window));
    }

    public NativeSurface nativeSurface() {
        return nativeSurface;
    }

    boolean matchesWindow(long handle) {
        return window == handle;
    }

    boolean isWayland() {
        return nativeSurface.type() == NativeSurface.Type.WAYLAND;
    }

    long flags() {
        return SDLVideo.SDL_GetWindowFlags(window);
    }

    public boolean syncWindow() {
        return SDLVideo.SDL_SyncWindow(window);
    }

    public PixelSize pixelSize() {
        try (var stack = MemoryStack.stackPush()) {
            var width = stack.mallocInt(1);
            var height = stack.mallocInt(1);
            if (SDLVideo.SDL_GetWindowSizeInPixels(window, width, height) && width.get(0) > 0 && height.get(0) > 0)
                return new PixelSize(width.get(0), height.get(0));
            return null;
        }
    }

    PixelSize presentableSize(long flags) {
        return iconified.getAsBoolean() || (flags & UNPRESENTABLE) != 0 ? null : pixelSize();
    }

    private boolean isPresentable() {
        return presentableSize(flags()) != null;
    }
}
