package dev.luciora.client.renderpearl;

import com.google.gson.JsonParseException;
import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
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
import dev.luciora.bridge.Capabilities;
import dev.luciora.client.WorldScene;
import dev.luciora.client.config.LucioraConfig;
import dev.luciora.client.config.PipelineConfigs;
import dev.luciora.client.rhi.NativeBuffer;
import dev.luciora.client.rhi.NativeEnvironment;
import dev.luciora.client.rhi.NativeRenderer;
import dev.luciora.client.rhi.NativeRuntime;
import dev.luciora.diagnostics.ExtractionProfile;
import dev.luciora.diagnostics.SurfaceMaterial;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.file.Path;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.OptionalDouble;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.Executor;
import java.util.function.BooleanSupplier;
import java.util.function.Supplier;

import org.slf4j.LoggerFactory;

public final class LucioraGpuDevice implements GpuDevice, AutoCloseable {
    private final LucioraGpuDeviceBackend backend;
    private final FrontendGpuDevice frontend;
    private final LucioraPrograms programs;
    private final Path gameDirectory;
    private final List<ExtractionProfile.RegisteredPipeline> registeredPipelines;
    private final ExtractionProfile extractionProfile;
    private final boolean lockedImprovedTransparency;
    private boolean warnedTransparencyChange;
    private PipelineConfigs pipelineConfigs;
    private final Map<String, String> activePipelineConfigs = new HashMap<>();

    public void reloadPipelineConfigs() throws IOException {
        encoder.submit();
        PipelineConfigs reloaded = PipelineConfigs.loadStrict(gameDirectory);
        String active = backend.renderer.worldPipeline();
        String json = reloaded.jsonFor(active);
        if (!backend.renderer.tryConfigureWorldRenderer(active, json)) {
            throw new IllegalArgumentException("Active pipeline " + active + " rejected reloaded configuration");
        }
        pipelineConfigs = reloaded;
        activePipelineConfigs.clear();
        activePipelineConfigs.put(active, json);
    }

    public void tryReloadPipelineConfigs() {
        try {
            reloadPipelineConfigs();
        } catch (IOException | JsonParseException | IllegalArgumentException failure) {
            LoggerFactory.getLogger("luciora").warn("Cannot reload config/{}: {}; keeping active configuration", PipelineConfigs.FILE_NAME, failure.getMessage());
        }
    }

    public boolean configureWorldPipeline(String id, String json) {
        return configureWorldPipeline(id, json, false);
    }

    public boolean configureWorldPipeline(String id, String patchJson, boolean merge) {
        encoder.submit();
        String payload = patchJson;
        if (merge) {
            String base = activePipelineConfigs.getOrDefault(id, pipelineConfigs.jsonFor(id));
            try {
                payload = PipelineConfigs.mergeJson(base, patchJson);
            } catch (RuntimeException failure) {
                LoggerFactory.getLogger("luciora").warn("Invalid pipeline JSON patch for {}: {}", id, failure.getMessage());
                return false;
            }
        }
        if (!backend.renderer.tryConfigureWorldRenderer(id, payload)) {
            return false;
        }
        activePipelineConfigs.put(id, payload);
        return true;
    }

    public String activePipelineConfig(String id) {
        return activePipelineConfigs.getOrDefault(id, pipelineConfigs.jsonFor(id));
    }

    public void saveWorldPipelineConfig(String id, String json) throws IOException {
        encoder.submit();
        if (!backend.renderer.tryConfigureWorldRenderer(id, json)) {
            throw new IllegalArgumentException("Pipeline " + id + " rejected configuration");
        }
        pipelineConfigs = PipelineConfigs.savePipeline(gameDirectory, id, json);
        activePipelineConfigs.put(id, pipelineConfigs.jsonFor(id));
    }

    private void applyPipelineConfig(NativeRenderer renderer, String id) {
        String json = pipelineConfigs.jsonFor(id);
        if (renderer.tryConfigureWorldRenderer(id, json)) {
            activePipelineConfigs.put(id, json);
            return;
        }
        LoggerFactory.getLogger("luciora").warn("Pipeline {} rejected config {}; keeping defaults", id, json);
        renderer.configureWorldRenderer(id, "{}");
        activePipelineConfigs.put(id, "{}");
    }

    private final FrontendCommandEncoder encoder;

    record UiLayer(GpuTextureView mirror, GpuTextureView target) {
    }

    static final ScopedValue<UiLayer> UI_LAYER = ScopedValue.newInstance();
    private GpuTextureView uiTarget;
    private NativeBuffer shiftedProjection;
    private final GpuMaterialTable materials = new GpuMaterialTable();

    public void replaceMaterials(List<SurfaceMaterial> entries) {
        if (extractionProfile.materials()) {
            materials.replace(backend.renderer, entries);
        }
    }

    public NativeBuffer materialTable() {
        return extractionProfile.materials() ? materials.get(backend.renderer) : null;
    }

    private float jitterX;
    private float jitterY;

    /**
     * Request a subpixel offset for the next world canvas. A rejected canvas consumes the request unchanged.
     */
    public void jitter(float pixelsX, float pixelsY) {
        if (!(Math.abs(pixelsX) <= 0.5f && Math.abs(pixelsY) <= 0.5f)) {
            throw new IllegalArgumentException("Jitter outside the pixel");
        }
        jitterX = pixelsX;
        jitterY = pixelsY;
    }

    public String worldPipeline() {
        return backend.renderer.worldPipeline();
    }

    public ExtractionProfile extractionProfile() {
        return extractionProfile;
    }

    public List<ExtractionProfile.RegisteredPipeline> registeredWorldPipelines() {
        return registeredPipelines;
    }

    public boolean lockedImprovedTransparency() {
        return lockedImprovedTransparency;
    }

    public boolean shouldWarnTransparencyChange() {
        if (warnedTransparencyChange) {
            return false;
        }
        warnedTransparencyChange = true;
        return true;
    }

    public boolean prewarmShader(RenderPipeline pipeline, ShaderSource source, boolean trusted) {
        boolean zeroBase = trusted && backend() == NativeEnvironment.Backend.D3D12 && WorldScene.supportsZeroBaseTerrain(pipeline, source);
        return programs.prewarm(pipeline, source, trusted, zeroBase);
    }

    public void canvas(GpuTexture color, GpuTexture depth, GpuBufferSlice projection, float[] matrices, boolean tiled) {
        canvas(color, depth, projection, matrices, tiled, null);
    }

    public void canvas(GpuTexture color, GpuTexture depth, GpuBufferSlice projection, float[] matrices, boolean tiled, float[] outJitterNdc) {
        if (!backend.renderer.linearCanvas() || tiled) {
            jitterX = jitterY = 0;
            if (outJitterNdc != null) {
                outJitterNdc[0] = 0.0F;
                outJitterNdc[1] = 0.0F;
            }
            if (backend.renderer.linearCanvas()) {
                WorldScene.canvas(CanvasPolicy.CanvasVetoReason.TILED_OIT, null, "Tiled OIT", 0);
            } else {
                WorldScene.canvasMode(false);
            }
            return;
        }
        var tape = currentBatch();
        tape.canvas(color, depth, projection);
        float x = jitterX;
        float y = jitterY;
        jitterX = jitterY = 0;
        float ndcX = 2 * x / color.getWidth(0);
        float ndcY = -2 * y / color.getHeight(0);
        if (outJitterNdc != null) {
            outJitterNdc[0] = ndcX;
            outJitterNdc[1] = ndcY;
        }
        if (projection != null && projection.length() == 64 && (x != 0 || y != 0)) {
            if (shiftedProjection == null) {
                shiftedProjection = (NativeBuffer) createBuffer(() -> "Luciora.Jitter", GpuBuffer.USAGE_UNIFORM | GpuBuffer.USAGE_COPY_DST, 64);
            }
            tape.jitter(shiftedProjection, CanvasPolicy.shift(matrices, ndcX, ndcY));
        }
    }

    public void screen(GpuTextureView main, Runnable render) {
        var mirror = main.texture();
        if (!backend.renderer.linearCanvas() || !WorldScene.linearFrame() || mirror.getFormat() != GpuFormat.RGBA8_UNORM || main.baseMipLevel() != 0) {
            render.run();
            return;
        }
        int w = mirror.getWidth(0);
        int h = mirror.getHeight(0);
        if (uiTarget == null || uiTarget.texture().getWidth(0) != w || uiTarget.texture().getHeight(0) != h) {
            releaseUi();
            var image = createTexture("Luciora.UiLayer", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_TEXTURE_BINDING, GpuFormat.RGBA8_UNORM, w, h, 1, 1);
            try {
                uiTarget = createTextureView(image);
            } catch (RuntimeException | Error failure) {
                image.close();
                throw failure;
            }
        }
        ScopedValue.where(UI_LAYER, new UiLayer(main, uiTarget)).run(render);
    }

    private void releaseUi() {
        if (uiTarget != null) {
            var image = uiTarget.texture();
            uiTarget.close();
            image.close();
            uiTarget = null;
        }
    }

    public enum Phase {PRE_WORLD, WORLD, POST_WORLD}

    public void phase(Phase phase) {
        backend.encoder.phase(phase.ordinal());
    }

    public CommandTape currentBatch() {
        return backend.encoder.tape();
    }

    public LucioraConfig.PresentationLatency presentationLatency() {
        return backend.latency;
    }

    public void setPresentationLatency(LucioraConfig.PresentationLatency latency) {
        backend.renderer.checkOpen();
        try {
            LucioraConfig.savePresentationLatency(gameDirectory, latency);
        } catch (IOException | JsonParseException | IllegalArgumentException failure) {
            LoggerFactory.getLogger("luciora").warn("Cannot save presentation latency; applying it for this session", failure);
        }
        backend.latency = latency;
        if (backend.activeSurface != null) {
            backend.activeSurface.updatePresentationPolicy();
        }
    }

    public int backBufferCount() {
        return backend.backBufferCount;
    }

    public void setBackBufferCount(int count) {
        if (count != 0 && count != 2 && count != 3) {
            throw new IllegalArgumentException("Invalid backBufferCount " + count + " (expected 0, 2, or 3)");
        }
        backend.renderer.checkOpen();
        try {
            LucioraConfig.saveBackBufferCount(gameDirectory, count);
        } catch (IOException | JsonParseException | IllegalArgumentException failure) {
            LoggerFactory.getLogger("luciora").warn("Cannot save back buffer count; applying it for this session", failure);
        }
        if (backend.backBufferCount != count) {
            backend.backBufferCount = count;
            if (backend.activeSurface != null) {
                backend.activeSurface.recreateForPresentationChange();
            }
        }
    }

    public String savedWorldPipeline() {
        return LucioraConfig.savedWorldPipeline();
    }

    public void saveWorldPipeline(String pipelineId) throws IOException {
        LucioraConfig.saveWorldPipeline(gameDirectory, pipelineId);
    }

    public void savePbrFormat(String format) throws IOException {
        LucioraConfig.savePbrFormat(gameDirectory, format);
    }

    public void saveMaterialLut(String mode) throws IOException {
        LucioraConfig.saveMaterialLut(gameDirectory, mode);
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
        this(runtime, renderer, debug, gameDirectory, LucioraConfig.current(), false);
    }

    LucioraGpuDevice(NativeRuntime runtime, NativeRenderer renderer, boolean debug, Path gameDirectory, LucioraConfig config) {
        this(runtime, renderer, debug, gameDirectory, config, false);
    }

    LucioraGpuDevice(NativeRuntime runtime, NativeRenderer renderer, boolean debug, Path gameDirectory, LucioraConfig config, boolean improvedTransparency) {
        this.gameDirectory = gameDirectory;
        this.lockedImprovedTransparency = improvedTransparency;
        this.pipelineConfigs = PipelineConfigs.loadOrEmpty(gameDirectory);
        this.registeredPipelines = renderer.listWorldRenderers();
        String requested = config.worldPipeline();
        if (WorldScene.externalTerrainSource()) {
            int exclusiveOnly = Capabilities.RESIDENT_360_SCENE | Capabilities.EXACT_PRIMITIVE_MATERIAL | Capabilities.PURE_VOXEL_AO;
            for (var entry : registeredPipelines) {
                if (entry.id().equals(requested)) {
                    int missing = entry.profile().requiredCapabilities() & exclusiveOnly;
                    if (missing != 0) {
                        LoggerFactory.getLogger("luciora").warn("World pipeline '{}' requires exclusive terrain capabilities (0x{}) unavailable under external terrain ({}); falling back to {}", requested, Integer.toHexString(missing), WorldScene.terrainVetoEvidence(), LucioraConfig.DEFAULT_WORLD_PIPELINE);
                        requested = LucioraConfig.DEFAULT_WORLD_PIPELINE;
                    }
                    break;
                }
            }
        }
        ExtractionProfile locked = renderer.tryLockWorldRenderer(requested);
        if (locked == null) {
            LoggerFactory.getLogger("luciora").warn("World pipeline '{}' is unknown or unsupported on this device; falling back to {}", requested, LucioraConfig.DEFAULT_WORLD_PIPELINE);
            locked = renderer.lockWorldRenderer(LucioraConfig.DEFAULT_WORLD_PIPELINE);
        }
        this.extractionProfile = locked;
        ExtractionProfile.freeze(locked);
        applyPipelineConfig(renderer, locked.pipelineId());
        WorldScene.canvasMode(renderer.linearCanvas());
        programs = new LucioraPrograms(gameDirectory, runtime.environment());
        backend = new LucioraGpuDeviceBackend(runtime, renderer, debug, config);
        frontend = new FrontendGpuDevice(backend, new GpuDebugOptions(0, false, false, false, debug));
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

    public static String registrationStats() {
        return LucioraPipeline.registrationStats();
    }

    public GpuBuffer createFenceRotatedBuffer(int usage, long size, NativeBuffer.WriteSource source) {
        // Validate D3D12 indirect arguments in the CPU shadow without reading a write-combined upload heap.
        if (source == NativeBuffer.WriteSource.MAPPABLE_RING && usage == (GpuBuffer.USAGE_MAP_WRITE | GpuBuffer.USAGE_INDIRECT_PARAMETERS) && backend() == NativeEnvironment.Backend.D3D12 && WorldScene.usesPackedTerrain()) {
            return backend.renderer.createBuffer(usage, size, null, backend.encoder::writeStaging);
        }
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
        // A foreign terrain registration must revoke elision before asynchronous preparation begins.
        boolean trusted = WorldScene.trusted(pipeline, source);
        boolean zeroBase = trusted && backend() == NativeEnvironment.Backend.D3D12 && WorldScene.supportsZeroBaseTerrain(pipeline, source);
        if (pipeline.getPolygonMode() == PolygonMode.WIREFRAME && !backend.info.features().wireframeFillMode()) {
            LoggerFactory.getLogger("luciora").warn("Wireframe pipeline unavailable on this device: {}", pipeline.getLocation());
            return CompletableFuture.completedFuture(CompiledRenderPipeline.Pending.NULL);
        }
        return CompletableFuture.supplyAsync(() -> {
            try {
                int pushBytes = pipeline.pushConstantSize();
                if (pushBytes < 0 || pushBytes % 4 != 0 || pushBytes > backend.maxPushBytes)
                    throw new IllegalArgumentException("Unsupported push constant range " + pushBytes);
                var prepared = programs.prepare(pipeline, subpass, source, trusted, false);
                LucioraPipeline.Layout packed = null;
                if (zeroBase) {
                    try {
                        var candidate = programs.prepare(pipeline, subpass, source, trusted, true);
                        if (prepared.sameBindings(candidate)) {
                            packed = LucioraPipeline.prepare(backend.renderer, pipeline, subpass, candidate, null);
                        }
                    } catch (RuntimeException failure) {
                        LoggerFactory.getLogger("luciora").warn("Skipping zero-base variant for {}", pipeline.getLocation(), failure);
                    }
                }
                var layout = LucioraPipeline.prepare(backend.renderer, pipeline, subpass, prepared, packed);
                return () -> {
                    backend.renderer.checkOpen();
                    try {
                        return LucioraPipeline.register(backend.renderer, pipeline, subpass, layout, null, null);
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
        if (shiftedProjection != null) {
            shiftedProjection.close();
            shiftedProjection = null;
        }
        releaseUi();
        materials.close();
        backend.close();
    }
}
