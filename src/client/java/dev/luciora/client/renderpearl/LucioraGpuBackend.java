package dev.luciora.client.renderpearl;

import com.mojang.renderpearl.api.device.BackendCreationException;
import com.mojang.renderpearl.api.device.GpuBackend;
import com.mojang.renderpearl.api.device.GpuDebugOptions;
import com.mojang.renderpearl.api.device.GpuDevice;
import dev.luciora.bridge.NativeLibraryLocator;
import dev.luciora.bridge.NativePlatform;
import dev.luciora.client.config.LucioraConfig;
import dev.luciora.client.rhi.NativeEnvironment;
import dev.luciora.client.rhi.NativeRenderer;
import dev.luciora.client.rhi.NativeRuntime;

import java.io.IOException;
import java.nio.file.Path;

import net.fabricmc.loader.api.FabricLoader;
import org.lwjgl.sdl.SDLError;
import org.lwjgl.sdl.SDLVideo;
import org.slf4j.LoggerFactory;

public final class LucioraGpuBackend implements GpuBackend {
    private final NativeEnvironment.Backend backend;
    private final boolean improvedTransparency;
    private LucioraConfig config;
    private NativeEnvironment environment;

    public LucioraGpuBackend(NativeEnvironment.Backend backend) {
        this(backend, false);
    }

    public LucioraGpuBackend(NativeEnvironment.Backend backend, boolean improvedTransparency) {
        this.backend = backend;
        this.improvedTransparency = improvedTransparency;
    }

    @Override
    public String getName() {
        return "Luciora";
    }

    @Override
    public void loadLibrary() throws BackendCreationException {
        var loader = FabricLoader.getInstance();
        var gameDir = loader.getGameDir();
        try {
            config = LucioraConfig.current();
            var payload = NativeLibraryLocator.locateRuntime(
                    NativePlatform.current(),
                    System.getProperty("luciora.native.dir"),
                    gameDir,
                    LucioraGpuBackend.class.getClassLoader()).orElseThrow();
            environment = new NativeEnvironment(payload, backend, config.rhiValidation(), config.singleThread(), LoggerFactory.getLogger("luciora"));
        } catch (IOException | RuntimeException failure) {
            config = null;
            var error = new BackendCreationException("Cannot load Luciora: " + failure.getMessage(), BackendCreationException.Reason.PLATFORM_ERROR);
            error.initCause(failure);
            throw error;
        }
    }

    @Override
    public long createWindow(String title, int width, int height, long flags) {
        return SDLVideo.SDL_CreateWindow(title, width, height, flags & ~SDLVideo.SDL_WINDOW_VULKAN);
    }

    @Override
    public GpuDevice createDevice(String applicationName, int applicationVersion, GpuDebugOptions options) {
        Path gameDir = FabricLoader.getInstance().getGameDir();
        Path cacheDir = gameDir.resolve(".luciora").resolve("shader-cache").resolve("luisa");
        NativeRuntime runtime;
        if (backend == NativeEnvironment.Backend.VULKAN) {
            long window = SDLVideo.SDL_CreateWindow("", 1, 1, SDLVideo.SDL_WINDOW_HIDDEN);
            if (window == 0)
                throw new IllegalStateException("Cannot create Vulkan probe window: " + SDLError.SDL_GetError());
            try {
                runtime = environment.createRuntime(SdlNativeSurface.resolve(window, () -> false).nativeSurface(), cacheDir);
            } finally {
                SDLVideo.SDL_DestroyWindow(window);
            }
        } else {
            runtime = environment.createRuntime(cacheDir);
        }
        try {
            var renderer = runtime.createRenderer(NativeRenderer.SubmissionMode.AUTO);
            try {
                boolean debug = options.strictValidation() || options.useValidationLayers() || options.logLevel() > 0;
                return new LucioraGpuDevice(runtime, renderer, debug, gameDir, config, improvedTransparency);
            } catch (RuntimeException | Error failure) {
                renderer.close();
                throw failure;
            }
        } catch (RuntimeException | Error failure) {
            runtime.close();
            throw failure;
        }
    }

    @Override
    public void unloadLibrary() {
        config = null;
        if (environment != null) {
            environment.close();
            environment = null;
        }
    }
}
