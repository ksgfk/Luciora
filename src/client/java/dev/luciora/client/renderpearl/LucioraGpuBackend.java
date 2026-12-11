package dev.luciora.client.renderpearl;

import com.mojang.renderpearl.api.device.BackendCreationException;
import com.mojang.renderpearl.api.device.GpuBackend;
import com.mojang.renderpearl.api.device.GpuDebugOptions;
import com.mojang.renderpearl.api.device.GpuDevice;
import dev.luciora.bridge.NativeEnvironment;
import dev.luciora.bridge.NativeLibraryLocator;
import dev.luciora.bridge.NativeRuntime;
import dev.luciora.client.config.LucioraConfig;
import java.io.IOException;
import java.util.function.Supplier;
import net.fabricmc.loader.api.FabricLoader;
import org.lwjgl.sdl.SDLError;
import org.lwjgl.sdl.SDLVideo;
import org.slf4j.LoggerFactory;

public final class LucioraGpuBackend implements GpuBackend {
    private final NativeEnvironment.Backend backend;
    private LucioraConfig config;
    private NativeEnvironment environment;

    private final Supplier<LucioraGpuDevice.WorldResources> worldResources;

    public LucioraGpuBackend(NativeEnvironment.Backend backend, Supplier<LucioraGpuDevice.WorldResources> worldResources) {
        this.worldResources = worldResources;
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
            config = LucioraConfig.load(gameDir);
            var payload = new NativeLibraryLocator(gameDir, loader.getModContainer("luciora").orElseThrow()).locate().orElseThrow();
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
            var renderer = runtime.createRenderer(BuiltinShaderPack.load(), config.terrainSubmission());
            try {
                renderer.setActiveWorldRenderer(config.renderPipeline());
                renderer.configureWorldRenderer(config.renderPipeline(), config.rendererConfig(config.renderPipeline()));
                return new LucioraGpuDevice(runtime, renderer, options.useLabels(), FabricLoader.getInstance().getGameDir(), worldResources, config);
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
