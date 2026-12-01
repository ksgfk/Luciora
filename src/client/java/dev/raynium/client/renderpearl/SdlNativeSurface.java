package dev.raynium.client.renderpearl;

import dev.raynium.bridge.NativeSurface;
import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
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
            case "x11" -> new NativeSurface(NativeSurface.Type.X11, X11.connection(SDLProperties.SDL_GetPointerProperty(props, SDLVideo.SDL_PROP_WINDOW_X11_DISPLAY_POINTER, 0)),
                                            SDLProperties.SDL_GetNumberProperty(props, SDLVideo.SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0), presentable);
            case null, default -> throw new IllegalArgumentException("Unsupported SDL video driver: " + driver);
        };
    }

    private static final class X11 {
        private static final MethodHandle GET_CONNECTION = Linker.nativeLinker().downcallHandle(
            SymbolLookup.libraryLookup("libX11-xcb.so.1", Arena.global()).find("XGetXCBConnection").orElseThrow(),
            FunctionDescriptor.of(ValueLayout.ADDRESS, ValueLayout.ADDRESS));
        static long connection(long display) {
            if (display == 0)
                throw new IllegalArgumentException("Missing SDL X11 display");
            try {
                return ((MemorySegment)GET_CONNECTION.invokeExact(MemorySegment.ofAddress(display))).address();
            } catch (Throwable failure) {
                throw new IllegalStateException("Cannot obtain SDL XCB connection", failure);
            }
        }
    }
}
