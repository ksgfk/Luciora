package dev.luciora.client.renderpearl;

import com.mojang.renderpearl.api.device.BackendCreationException;
import com.mojang.renderpearl.api.device.GpuBackend;
import com.mojang.renderpearl.api.device.GpuDebugOptions;
import com.mojang.renderpearl.api.device.GpuDevice;
import dev.luciora.client.rhi.NativeEnvironment;
import dev.luciora.client.rhi.NativeLibraryLocator;
import dev.luciora.client.rhi.NativeRuntime;
import dev.luciora.client.rhi.NativeShaderPack;
import dev.luciora.client.rhi.NativeRenderer;
import java.nio.file.Files;
import dev.luciora.client.config.LucioraConfig;
import java.io.IOException;
import net.fabricmc.loader.api.FabricLoader;
import org.lwjgl.sdl.SDLError;
import org.lwjgl.sdl.SDLVideo;
import org.slf4j.LoggerFactory;

public final class LucioraGpuBackend implements GpuBackend {
    private final NativeEnvironment.Backend backend;
    private LucioraConfig config;
    private NativeEnvironment environment;
    private NativeShaderPack defaults;

    public LucioraGpuBackend(NativeEnvironment.Backend backend) {
        this.backend = backend;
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
            config = LucioraConfig.DEFAULT;
            var payload = new NativeLibraryLocator(gameDir, loader.getModContainer("luciora").orElseThrow()).locate().orElseThrow();
            try (var input = Files.newInputStream(payload.libraryPath().resolveSibling("default.lcsp"))) {
                defaults = NativeShaderPack.read(input);
            }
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
        NativeRuntime runtime;
        if (backend == NativeEnvironment.Backend.VULKAN) {
            long window = SDLVideo.SDL_CreateWindow("", 1, 1, SDLVideo.SDL_WINDOW_HIDDEN);
            if (window == 0)
                throw new IllegalStateException("Cannot create Vulkan probe window: " + SDLError.SDL_GetError());
            try {
                runtime = environment.createRuntime(SdlNativeSurface.resolve(window, () -> false).nativeSurface());
            } finally {
                SDLVideo.SDL_DestroyWindow(window);
            }
        } else {
            runtime = environment.createRuntime();
        }
        try {
            var renderer = runtime.createRenderer(defaults, NativeRenderer.SubmissionMode.AUTO);
            try {
                return new LucioraGpuDevice(runtime, renderer, options.useLabels(), FabricLoader.getInstance().getGameDir(), config);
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
