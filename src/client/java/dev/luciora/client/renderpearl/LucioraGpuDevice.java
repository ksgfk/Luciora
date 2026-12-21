package dev.luciora.client.renderpearl;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.commands.GpuQueryPool;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.device.DeviceInfo;
import com.mojang.renderpearl.api.device.GpuDebugOptions;
import com.mojang.renderpearl.api.device.GpuDevice;
import com.mojang.renderpearl.api.device.GpuSurface;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.pipeline.PolygonMode;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.pipeline.SpvModule;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuSampler;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import com.mojang.renderpearl.frontend.FrontendCommandEncoder;
import com.mojang.renderpearl.frontend.FrontendGpuDevice;
import com.mojang.renderpearl.util.ShaderCompileException;
import dev.luciora.client.rhi.NativeBuffer;
import dev.luciora.client.rhi.NativeEnvironment;
import dev.luciora.client.rhi.NativeRenderer;
import dev.luciora.client.rhi.NativeRuntime;
import dev.luciora.client.rhi.NativeShaderPack;
import dev.luciora.client.config.LucioraConfig;
import java.nio.ByteBuffer;
import java.nio.file.Path;
import java.util.HashSet;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.OptionalDouble;
import java.util.Set;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.Executor;
import java.util.function.BooleanSupplier;
import java.util.function.Supplier;
import org.slf4j.LoggerFactory;
public final class LucioraGpuDevice implements GpuDevice, AutoCloseable {
    private final LucioraGpuDeviceBackend backend;
    private final FrontendGpuDevice frontend;
    private final LucioraPrograms programs;
    private final ShaderPackResources shaderPacks;
    private volatile ShaderPackReloader.Snapshot activePacks;

    ShaderPackResources shaderPacks() {
        return shaderPacks;
    }

    public void replaceShaderPacks(List<NativeShaderPack> packs) {
        replaceShaderPacks(ShaderPackReloader.Snapshot.of(packs));
    }

    void publishShaderReload(ShaderOrigins.Reload reload) {
        replaceShaderPacks(reload.packs());
        compiledPipelines = reload.pipelines();
    }

    private void replaceShaderPacks(ShaderPackReloader.Snapshot next) {
        // Freeze draws that still reference the current materials before staging the next generation.
        encoder.submit();
        backend.renderer.replaceShaderPacks(next.packs());
        activePacks = next;
    }

    private final FrontendCommandEncoder encoder;
    record UiLayer(GpuTextureView mirror, GpuTextureView target) {}
    static final ScopedValue<UiLayer> UI_LAYER = ScopedValue.newInstance();

    private IdentityHashMap<RenderPipeline, Set<LucioraPipeline>> compiledPipelines = new IdentityHashMap<>();
    public enum Phase { PRE_WORLD, WORLD, POST_WORLD }

    public void phase(Phase phase) {
        backend.encoder.phase(phase.ordinal());
    }

    public CommandTape currentBatch() {
        return backend.encoder.tape();
    }

    public LucioraConfig.PresentationLatency presentationLatency() {
        return backend.latency;
    }

    public NativeRenderer nativeRenderer() {
        return backend.renderer;
    }
    public NativeEnvironment.Backend backend() {
        return backend.runtime.backend();
    }
    public LucioraGpuDevice(NativeRuntime runtime, NativeRenderer renderer, boolean debug) {
        this(runtime, renderer, debug, Path.of("."));
    }
    public LucioraGpuDevice(NativeRuntime runtime, NativeRenderer renderer, boolean debug, Path gameDirectory) {
        this(runtime, renderer, debug, gameDirectory, LucioraConfig.DEFAULT);
    }

    LucioraGpuDevice(NativeRuntime runtime, NativeRenderer renderer, boolean debug, Path gameDirectory,
                     LucioraConfig config) {
        activePacks = ShaderPackReloader.Snapshot.of(List.of(renderer.initialSrpPack()));
        programs = new LucioraPrograms(gameDirectory, runtime.environment(), activePacks);
        shaderPacks = new ShaderPackResources(runtime.environment(), gameDirectory, renderer.initialSrpPack());
        backend = new LucioraGpuDeviceBackend(runtime, renderer, debug, config);
        frontend = new FrontendGpuDevice(backend, new GpuDebugOptions(0, false, debug, false, false, debug));
        encoder = new FrontendCommandEncoder(null, frontend, backend.encoder) {
            @Override
            public RenderPass createRenderPass(RenderPassDescriptor descriptor) {
                CommandTape.validatePass(descriptor);
                return super.createRenderPass(descriptor);
            }
            @Override
            public void submit() {
                if (isInRenderPass())
                    throw new IllegalStateException("Close the render pass before submission");
                super.submit();
            }
        };
    }
    @Override
    public CommandEncoder createCommandEncoder() {
        return encoder;
    }
    @Override
    public GpuSurface createSurface(long window, BooleanSupplier iconified, boolean dxgi) {
        return backend.createSurface(window, iconified, dxgi);
    }

    public void windowClosing(long window) {
        if (backend.activeSurface != null)
            backend.activeSurface.windowClosing(window);
    }

    public boolean supportsLowLatency() {
        return backend.supportsLowLatency;
    }
    public void paceBeforeInput() {
        paceBeforeInput(0, false);
    }
    public void paceBeforeInput(int fps, boolean throttled) {
        markLatency(NativeRenderer.LatencyMarker.SIMULATION_END);
        if (backend.activeSurface != null)
            backend.activeSurface.paceBeforeInput(fps, throttled);
    }
    public boolean reflexSlept() {
        return backend.activeSurface != null && backend.activeSurface.reflexSlept();
    }
    public void markLatency(NativeRenderer.LatencyMarker marker) {
        backend.renderer.markLatency(marker);
    }
    public void beforeWindowModeChange(long window) {
        if (backend.activeSurface != null)
            backend.activeSurface.windowModeChanging(window);
    }

    public void onWindowSurfaceEvent(long window, int type) {
        if (backend.activeSurface != null)
            backend.activeSurface.onWindowEvent(window, type);
    }
    @Override
    public GpuSampler createSampler(AddressMode u, AddressMode v, FilterMode min, FilterMode mag, int anisotropy, OptionalDouble maxLod) {
        return backend.createSampler(u, v, min, mag, anisotropy, maxLod);
    }
    @Override
    public GpuTexture createTexture(Supplier<String> label, int usage, GpuFormat format, int w, int h, int layers, int mips) {
        return createTexture(label == null ? null : label.get(), usage, format, w, h, layers, mips);
    }
    @Override
    public GpuTexture createTexture(String label, int usage, GpuFormat format, int w, int h, int layers, int mips) {
        return frontend.createTexture(label, usage, format, w, h, layers, mips);
    }
    @Override
    public GpuTextureView createTextureView(GpuTexture texture) {
        return createTextureView(texture, 0, texture.getMipLevels());
    }
    @Override
    public GpuTextureView createTextureView(GpuTexture texture, int base, int count) {
        return backend.createTextureView(texture, base, count);
    }
    public GpuBuffer createFenceRotatedBuffer(int usage, long size, NativeBuffer.WriteSource source) {
        return backend.renderer.createFenceRotatedBuffer(usage, size, backend.encoder::writeStaging, source);
    }
    @Override
    public GpuBuffer createBuffer(Supplier<String> label, int usage, long size) {
        return backend.createBuffer(label, usage, size);
    }
    @Override
    public GpuBuffer createBuffer(Supplier<String> label, int usage, ByteBuffer data) {
        return backend.createBuffer(label, usage, data);
    }
    @Override
    public List<String> getLastDebugMessages() {
        return backend.getLastDebugMessages();
    }
    @Override
    public boolean isDebuggingEnabled() {
        return backend.isDebuggingEnabled();
    }
    @Override
    public DeviceInfo getDeviceInfo() {
        return backend.info;
    }
    @Override
    public GpuQueryPool createTimestampQueryPool(int size) {
        return backend.createTimestampQueryPool(size);
    }
    @Override
    public SpvModule createSpvModule(String name, ByteBuffer source, ShaderType stage, String entryPoint) throws ShaderCompileException {
        return frontend.createSpvModule(name, source, stage, entryPoint);
    }

    @Override
    public CompiledRenderPipeline.Pending compilePipeline(CompiledRenderPipeline.CreateInfo info) {
        return frontend.compilePipeline(info);
    }

    public CompletableFuture<CompiledRenderPipeline.Pending> compilePipeline(RenderPipeline pipeline, RenderPassLayout.Subpass subpass, ShaderSource source, Executor executor) {
        if (pipeline.getPolygonMode() == PolygonMode.WIREFRAME && !backend.info.features().wireframeFillMode()) {
            LoggerFactory.getLogger("luciora").warn("Wireframe pipeline unavailable on this device: {}", pipeline.getLocation());
            return CompletableFuture.completedFuture(CompiledRenderPipeline.Pending.NULL);
        }
        return CompletableFuture.supplyAsync(() -> {
            try {
                int pushBytes = pipeline.pushConstantSize();
                if (pushBytes < 0 || pushBytes % 4 != 0 || pushBytes > backend.maxPushBytes)
                    throw new IllegalArgumentException("Unsupported push constant range " + pushBytes);
                var reload = ShaderOrigins.reload(source);
                var packs = reload != null && reload.packs() != null ? reload.packs() : activePacks;
                var prepared = programs.prepare(pipeline, subpass, source, packs);
                return () -> {
                    backend.renderer.checkOpen();
                    var registry = reload != null && reload.packs() != null ? reload.pipelines() : compiledPipelines;
                    try {
                        return LucioraPipeline.register(backend.renderer, pipeline, subpass, prepared, (key, value) -> {
                            registry.computeIfAbsent(key, ignored -> new HashSet<>()).add(value);
                        }, (key, value) -> {
                            var variants = registry.get(key);
                            if (variants != null && variants.remove(value)) {
                                if (variants.isEmpty())
                                    registry.remove(key);
                            }
                        });
                    } catch (RuntimeException failure) {
                        LoggerFactory.getLogger("luciora").error("Cannot register pipeline {}", pipeline.getLocation(), failure);
                        return null;
                    }
                };
            } catch (RuntimeException failure) {
                LoggerFactory.getLogger("luciora").error("Cannot prepare pipeline {}", pipeline.getLocation(), failure);
                return CompiledRenderPipeline.Pending.NULL;
            }
        }, executor);
    }
    @Override
    public void close() {
        compiledPipelines.clear();
        backend.close();
    }
}
