package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.renderpearl.api.device.GpuSurface.PresentMode;
import dev.luciora.client.renderpearl.CommandTape;
import dev.luciora.client.renderpearl.SdlNativeSurface;
import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.foreign.ValueLayout;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.concurrent.atomic.AtomicReference;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;
import org.lwjgl.sdl.SDLError;
import org.lwjgl.sdl.SDLEvents;
import org.lwjgl.sdl.SDLInit;
import org.lwjgl.sdl.SDLVideo;
import org.lwjgl.system.MemoryStack;
@Tag("native")
class NativeWindowSurfaceTest {
    @TempDir
    Path gameDirectory;
    static final class Window implements AutoCloseable {
        final long handle;
        final SdlNativeSurface probe;
        final NativeSurface surface;
        boolean iconified;
        Window() {
            if (!SDLInit.SDL_Init(SDLInit.SDL_INIT_VIDEO))
                throw new IllegalStateException(SDLError.SDL_GetError());
            handle = SDLVideo.SDL_CreateWindow("Luciora swapchain test", 640, 360,
                                               SDLVideo.SDL_WINDOW_HIDDEN | SDLVideo.SDL_WINDOW_RESIZABLE | SDLVideo.SDL_WINDOW_HIGH_PIXEL_DENSITY);
            if (handle == 0) {
                SDLInit.SDL_Quit();
                throw new IllegalStateException(SDLError.SDL_GetError());
            }
            try {
                probe = SdlNativeSurface.resolve(handle, () -> iconified);
                surface = probe.nativeSurface();
                if ("x11".equals(SDLVideo.SDL_GetCurrentVideoDriver()))
                    assertEquals(NativeSurface.Type.XLIB, surface.type());
                var requested = System.getenv("SDL_VIDEO_DRIVER");
                if ("x11".equals(requested) || "wayland".equals(requested))
                    assertEquals(requested, SDLVideo.SDL_GetCurrentVideoDriver());
                assertTrue(SDLVideo.SDL_ShowWindow(handle), SDLError::SDL_GetError);
                sync();
            } catch (RuntimeException | Error failure) {
                close();
                throw failure;
            }
        }
        void pump() {
            SDLEvents.SDL_PumpEvents();
        }
        void sync() {
            assertTrue(probe.syncWindow(), SDLError::SDL_GetError);
            pump();
        }
        void hide() {
            assertTrue(SDLVideo.SDL_HideWindow(handle), SDLError::SDL_GetError);
            sync();
        }
        void show() {
            assertTrue(SDLVideo.SDL_ShowWindow(handle), SDLError::SDL_GetError);
            sync();
        }
        Output attach(NativeRenderer renderer, PresentMode mode) {
            var size = probe.pixelSize();
            assertNotNull(size);
            return attach(renderer, size.width(), size.height(), mode);
        }
        Output attach(NativeRenderer renderer, int width, int height, PresentMode mode) {
            renderer.attachSurface(surface, null);
            return new Output(this, renderer, width, height, mode);
        }
        void resize(Output output, PresentMode mode) {
            var size = probe.pixelSize();
            assertNotNull(size);
            output.resize(size.width(), size.height(), mode);
        }
        void makeUndrawable() throws Throwable {
            if (surface.type() != NativeSurface.Type.WIN32) {
                iconified = true;
                return;
            }
            try (var arena = Arena.ofConfined(); var stack = MemoryStack.stackPush()) {
                var top = stack.mallocInt(1);
                var left = stack.mallocInt(1);
                var bottom = stack.mallocInt(1);
                var right = stack.mallocInt(1);
                assertTrue(SDLVideo.SDL_GetWindowBordersSize(handle, top, left, bottom, right));
                var symbols = SymbolLookup.libraryLookup("user32.dll", arena);
                var linker = Linker.nativeLinker();
                var integer = ValueLayout.JAVA_INT;
                var address = ValueLayout.ADDRESS;
                var resize = linker.downcallHandle(symbols.find("SetWindowPos").orElseThrow(),
                                                   FunctionDescriptor.of(integer, address, address, integer, integer, integer, integer, integer));
                var window = MemorySegment.ofAddress(surface.window());
                assertNotEquals(0, (int)resize.invokeExact(window, MemorySegment.NULL, 0, 0,
                                                           left.get(0) + right.get(0), top.get(0) + bottom.get(0), 0x16));
                pump();
                var bounds = arena.allocate(16, 4);
                var query = linker.downcallHandle(symbols.find("GetClientRect").orElseThrow(),
                                                  FunctionDescriptor.of(integer, address, address));
                assertNotEquals(0, (int)query.invokeExact(window, bounds));
                int width = bounds.get(integer, 8) - bounds.get(integer, 0), height = bounds.get(integer, 12) - bounds.get(integer, 4);
                assertTrue(width == 0 || height == 0, "Expected zero client area, got " + width + "x" + height);
            }
        }
        @Override
        public void close() {
            SDLVideo.SDL_DestroyWindow(handle);
            SDLInit.SDL_Quit();
        }
    }
    static final class Output implements AutoCloseable {
        final Window window;
        final NativeRenderer renderer;
        int width, height;
        PresentMode mode;
        private boolean wasHidden;
        boolean displayChanged;
        Output(Window window, NativeRenderer renderer, int width, int height, PresentMode mode) {
            this.window = window;
            this.renderer = renderer;
            resize(width, height, mode);
        }
        void resize(int width, int height, PresentMode mode) {
            this.width = width;
            this.height = height;
            this.mode = mode;
        }
        NativeRenderer.SurfaceState state() {
            boolean visible = window.probe.isPresentable() && window.probe.pixelSize() != null;
            int flags = switch (mode) {
                case FIFO -> NativeRenderer.SurfaceState.VSYNC;
                case IMMEDIATE -> NativeRenderer.SurfaceState.ALLOW_TEARING;
                default -> 0;
            };
            flags |= visible ? NativeRenderer.SurfaceState.VISIBLE : NativeRenderer.SurfaceState.HIDDEN;
            if (visible && wasHidden && window.surface.type() == NativeSurface.Type.WAYLAND)
                flags |= NativeRenderer.SurfaceState.RECREATE;
            if (visible && displayChanged) {
                flags |= NativeRenderer.SurfaceState.DISPLAY_CHANGED;
                displayChanged = false;
            }
            wasHidden = !visible;
            return new NativeRenderer.SurfaceState(width, height, flags);
        }
        @Override
        public void close() {
            renderer.detachSurface();
        }
    }
    private static NativeRuntime probedRuntime(NativeEnvironment env, NativeEnvironment.Backend backend) {
        if (backend != NativeEnvironment.Backend.VULKAN)
            return env.createRuntime();
        assertTrue(SDLInit.SDL_Init(SDLInit.SDL_INIT_VIDEO));
        try {
            long window = SDLVideo.SDL_CreateWindow("Luciora probe", 1, 1, SDLVideo.SDL_WINDOW_HIDDEN);
            assertNotEquals(0, window);
            try {
                var surface = SdlNativeSurface.resolve(window, () -> false).nativeSurface();
                return env.createRuntime(surface);
            } finally {
                SDLVideo.SDL_DestroyWindow(window);
            }
        } finally {
            SDLInit.SDL_QuitSubSystem(SDLInit.SDL_INIT_VIDEO);
        }
    }

    private static void resizeWithPresentsInFlight(Window window, NativeRenderer renderer, Output output) {
        try (var texture = renderer.createTexture(8, 4, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK)) {
            var region = new CommandTape.Region(texture, 0, 0, 0, 0, 8, 4);
            long before = renderer.flush().presented();
            for (int width : new int[] {720, 960, 800, 640}) {
                assertTrue(SDLVideo.SDL_SetWindowSize(window.handle, width, 360));
                window.sync();
                window.resize(output, PresentMode.IMMEDIATE);
                for (int frame = 0; frame < 6; frame++) {
                    try (var tape = new CommandTape(renderer)) {
                        tape.clearColor(region, 0, 1, 0, 1);
                        tape.blitToSurface(texture, 0, output.state());
                        tape.submit();
                    }
                }
            }
            assertTrue(renderer.flush().presented() > before);
        }
    }

    private static void awaitPresentation(Window window, NativeRenderer renderer, Output output) throws InterruptedException {
        long deadline = System.nanoTime() + 5_000_000_000L;
        do {
            window.pump();
            if (NativeTestSupport.blit(renderer, output))
                return;
            Thread.sleep(5);
        } while (System.nanoTime() < deadline);
        throw new AssertionError("Window did not present after reconfiguration");
    }
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void presentsResizesSkipsAndRecreatesAfterFailedPreparation(NativeEnvironment.Backend backend) throws Throwable {
        try (var environment = new NativeEnvironment(NativeTestSupport.locate(gameDirectory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = probedRuntime(environment, backend)) {
            var info = runtime.deviceInfo();
            assertEquals(backend.nativeValue(), info.backend());
            assertFalse(info.name().isBlank());
            assertFalse(info.vendor().isBlank());
            assertTrue(info.transfer().hostCoherentAtomSize() >= 1);
            if (backend == NativeEnvironment.Backend.D3D12)
                assertEquals(1, info.transfer().hostCoherentAtomSize());
            assertTrue(info.maxTextureSize() >= 1920);
            assertTrue(info.maxColorAttachments() >= 2);
            assertTrue(info.uniformOffsetAlignment() > 0);
            assertTrue(info.maxAnisotropy() >= 1);
            for (int generation = 0; generation < 2; generation++) {
                try (var window = new Window(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
                     var chain = window.attach(renderer, PresentMode.IMMEDIATE)) {
                    assertThrows(IllegalStateException.class, runtime::close);
                    assertThrows(IllegalStateException.class, () -> window.attach(renderer, PresentMode.MAILBOX));
                    assertThrows(IllegalStateException.class, () -> window.attach(renderer, 640, 360, PresentMode.FIFO));
                    var wrongThread = new AtomicReference<Throwable>();
                    var worker = new Thread(() -> {try { NativeTestSupport.blit(renderer,chain); } catch(Throwable failure) {wrongThread.set(failure);} });
                    worker.start();
                    worker.join();
                    assertInstanceOf(IllegalStateException.class, wrongThread.get());
                    int presented = 0;
                    long started = System.nanoTime();
                    int attempts = 0;
                    while (presented < 120 && attempts++ < 240) {
                        window.pump();
                        if (NativeTestSupport.blit(renderer, chain))
                            presented++;
                    }
                    assertEquals(120, presented);
                    System.out.printf("Swapchain backend=%s requested=IMMEDIATE attempts=%d presented=%d fps=%.1f%n",
                                      backend, attempts, presented, presented * 1e9 / (System.nanoTime() - started));
                    for (var mode : PresentMode.values())
                        for (int[] size : new int[][] {{640, 360}, {1281, 721}, {1920, 1080}}) {
                            assertTrue(SDLVideo.SDL_SetWindowSize(window.handle, size[0], size[1]));
                            window.sync();
                            window.resize(chain, mode);
                            awaitPresentation(window, renderer, chain);
                        }
                    resizeWithPresentsInFlight(window, renderer, chain);
                    assertEquals(0, renderer.displayStatus().outputMode());
                    renderer.setActiveWorldRenderer("luciora:urp");
                    for (int mode : new int[] {1, 2, 3, 0}) {
                        renderer.setHdrConfig(mode, 600, 200, 120);
                        chain.displayChanged = true;
                        awaitPresentation(window, renderer, chain);
                        var status = renderer.displayStatus();
                        assertEquals(600f, status.effectivePeakNits());
                        assertEquals(200f, status.effectivePaperWhiteNits());
                        assertEquals(120f, status.effectiveUiNits());
                        assertTrue(status.outputMode() >= 0 && status.outputMode() <= 2);
                        if (!status.hdrSupported() || mode == 0)
                            assertEquals(0, status.outputMode());
                    }
                    renderer.setActiveWorldRenderer("luciora:vanilla");
                    boolean wayland = window.surface.type() == NativeSurface.Type.WAYLAND;
                    window.hide();
                    assertFalse(NativeTestSupport.blit(renderer, chain));
                    window.show();

                    window.resize(chain, PresentMode.FIFO);
                    awaitPresentation(window, renderer, chain);

                    window.makeUndrawable();
                    assertFalse(NativeTestSupport.blit(renderer, chain));
                    window.iconified = false;

                    assertTrue(SDLVideo.SDL_SetWindowSize(window.handle, 640, 360));
                    window.sync();
                    window.resize(chain, PresentMode.IMMEDIATE);
                    awaitPresentation(window, renderer, chain);

                    assertTrue(SDLVideo.SDL_MinimizeWindow(window.handle));
                    boolean minimizeApplied = SDLVideo.SDL_SyncWindow(window.handle);
                    window.pump();
                    boolean minimized = (SDLVideo.SDL_GetWindowFlags(window.handle) & SDLVideo.SDL_WINDOW_MINIMIZED) != 0;
                    if (window.surface.type() == NativeSurface.Type.WIN32)
                        assertTrue(minimizeApplied && minimized);
                    if (minimized)
                        assertFalse(NativeTestSupport.blit(renderer, chain));
                    else
                        awaitPresentation(window, renderer, chain);

                    assertTrue(SDLVideo.SDL_RestoreWindow(window.handle));
                    SDLVideo.SDL_SyncWindow(window.handle);
                    window.pump();
                    // A Wayland compositor may require user activation to unminimize a toplevel.
                    if (wayland && !window.probe.isPresentable())
                        assertFalse(NativeTestSupport.blit(renderer, chain));
                    else {
                        window.resize(chain, PresentMode.IMMEDIATE);
                        awaitPresentation(window, renderer, chain);
                    }
                }
            }
        }
    }
}
