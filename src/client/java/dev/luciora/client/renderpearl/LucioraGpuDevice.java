package dev.luciora.client.renderpearl;

import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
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
import com.mojang.renderpearl.frontend.FrontendRenderPass;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import com.mojang.renderpearl.util.ShaderCompileException;
import com.mojang.renderpearl.util.TextureViewAndSampler;
import dev.luciora.bridge.NativeBuffer;
import dev.luciora.bridge.NativeEnvironment;
import dev.luciora.bridge.NativeRenderer;
import dev.luciora.bridge.NativeTexture;
import dev.luciora.bridge.NativeRuntime;
import dev.luciora.bridge.NativeShaderPack;
import dev.luciora.client.config.LucioraConfig;
import java.io.IOException;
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
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.LevelRenderer;
import org.joml.Matrix4fc;
import org.slf4j.LoggerFactory;
public final class LucioraGpuDevice implements GpuDevice, AutoCloseable {
    public static final ScopedValue<Matrix4fc> VIEW_MODEL_PROJECTION = ScopedValue.newInstance();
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
        var previous = activePacks;
        String previousPipeline = activeRenderPipeline;
        replaceShaderPacks(reload.packs());
        try {
            applyWorldRenderer(preferredRenderPipeline);
        } catch (RuntimeException failure) {
            replaceShaderPacks(previous);
            applyWorldRenderer(previousPipeline);
            throw failure;
        }
        compiledPipelines = reload.pipelines();
        refreshTerrainIds();
    }

    private void replaceShaderPacks(ShaderPackReloader.Snapshot next) {
        // Freeze draws that still reference the current materials before staging the next generation.
        encoder.submit();
        backend.renderer.replaceShaderPacks(next.packs());
        activePacks = next;
    }

    private final FrontendCommandEncoder encoder;
    private boolean needsTerrainIds;

    private void refreshTerrainIds() {
        needsTerrainIds = compiledPipelines.values().stream().flatMap(Set::stream).anyMatch(pipeline -> pipeline.logicalTerrainIds);
    }

    public interface WorldResources {
        CommandTape.TerrainView capture(LevelRenderer level, NativeRenderer renderer, CommandTape batch, boolean needsDrawIds);
        void drainClosed(CommandTape tape);
        void retire(NativeRenderer renderer, CommandTape tape);
        void close(NativeRenderer renderer);
    }

    private final Path gameDirectory;
    private final LucioraConfig config;
    private String activeRenderPipeline;
    private String urpConfig;
    private boolean urpShadows;
    private boolean hdrPipeline;
    private LucioraConfig.HdrSettings hdr;

    private GpuTextureView uiTarget;
    record UiLayer(GpuTextureView mirror, GpuTextureView target) {}
    static final ScopedValue<UiLayer> UI_LAYER = ScopedValue.newInstance();

    public boolean isHdrDisplayActive() {
        return hdrPipeline && hdr.mode() != LucioraConfig.HdrMode.OFF && nativeRenderer().displayStatus().outputMode() != 0;
    }

    public void renderHdrUi(GpuTextureView main, Runnable render) {
        int width = main.getWidth(0), height = main.getHeight(0);
        if (uiTarget == null || uiTarget.getWidth(0) != width || uiTarget.getHeight(0) != height) {
            releaseFrameTargets();
            var image = createTexture("Luciora UI", GpuTexture.USAGE_TEXTURE_BINDING | GpuTexture.USAGE_RENDER_ATTACHMENT,
                                      GpuFormat.RGBA8_UNORM, width, height, 1, 1);
            try {
                uiTarget = createTextureView(image);
            } catch (RuntimeException | Error failure) {
                image.close();
                throw failure;
            }
        }
        var layer = new UiLayer(main, uiTarget);
        clearUi(layer);
        ScopedValue.where(UI_LAYER, layer).run(render);
        currentBatch().compositeUi(layer);
    }

    public void processUiEffect(Runnable effect) {
        var layer = UI_LAYER.isBound() ? UI_LAYER.get() : null;
        if (layer == null) {
            effect.run();
            return;
        }
        // A full-screen effect reads the world and the HUD, then replaces the main image.
        // Keep its writes on the mirror and start a fresh layer for the menu.
        currentBatch().compositeUi(layer);
        ScopedValue.where(UI_LAYER, null).run(effect);
        clearUi(layer);
    }

    private void clearUi(UiLayer layer) {
        var target = layer.target();
        var region = new CommandTape.Region((NativeTexture)target.texture(), 0, 0, 0, 0, target.getWidth(0), target.getHeight(0));
        currentBatch().clearColor(region, 0, 0, 0, 0);
    }

    public boolean supportsHdrPipeline() {
        return hdrPipeline;
    }
    public boolean rendersShadows() {
        return hdrPipeline && urpShadows;
    }
    public JsonObject urpSettings() {
        return JsonParser.parseString(urpConfig).getAsJsonObject();
    }
    public void previewUrpSettings(JsonObject settings) {
        String next = settings.toString();
        if (next.equals(urpConfig))
            return;
        nativeRenderer().configureWorldRenderer("luciora:urp", next);
        urpConfig = next;
        urpShadows = !settings.has("shadowResolution") || settings.get("shadowResolution").getAsInt() != 0;
    }
    public void saveUrpSettings() throws IOException {
        LucioraConfig.saveUrpSettings(gameDirectory, urpSettings());
    }
    public LucioraConfig.HdrSettings hdrSettings() {
        return hdr;
    }
    private void applyHdr(LucioraConfig.HdrSettings settings) {
        nativeRenderer().setHdrConfig(settings.mode().ordinal(), settings.peak(), settings.paper(), settings.ui());
        hdr = settings;
    }
    public void setHdrMode(LucioraConfig.HdrMode mode) {
        applyHdr(new LucioraConfig.HdrSettings(mode, hdr.peak(), hdr.paper(), hdr.ui()));
        try {
            LucioraConfig.saveHdrMode(gameDirectory, mode);
        } catch (IOException failure) {
            LoggerFactory.getLogger("luciora").warn("Cannot save HDR mode", failure);
        }
    }
    public void setHdrLuminance(LucioraConfig.HdrLuminance control, int nits) {
        applyHdr(hdr.with(control, nits));
        try {
            LucioraConfig.saveHdrLuminance(gameDirectory, control, nits);
        } catch (IOException failure) {
            LoggerFactory.getLogger("luciora").warn("Cannot save {}", control.field, failure);
        }
    }
    private String preferredRenderPipeline;
    private final WorldResources terrain;
    public String preferredRenderPipeline() {
        return preferredRenderPipeline;
    }
    public CompletableFuture<Void> saveRenderPipeline(String pipeline) throws IOException {
        if (preferredRenderPipeline.equals(pipeline))
            return CompletableFuture.completedFuture(null);
        preferredRenderPipeline = LucioraConfig.saveRenderPipeline(gameDirectory, pipeline);
        return Minecraft.getInstance().reloadResourcePacks().whenComplete((ignored, failure) -> {
            if (failure != null && preferredRenderPipeline.equals(pipeline)) {
                preferredRenderPipeline = activeRenderPipeline;
                try {
                    LucioraConfig.saveRenderPipeline(gameDirectory, activeRenderPipeline);
                } catch (IOException error) {
                    failure.addSuppressed(error);
                }
                LoggerFactory.getLogger("luciora").warn("Cannot reload render pipeline {}", pipeline, failure);
            }
        });
    }
    public LucioraConfig.PresentationLatency presentationLatency() {
        return backend.latency;
    }
    public void setPresentationLatency(LucioraConfig.PresentationLatency latency) {
        backend.renderer.checkOpen();
        try {
            LucioraConfig.savePresentationLatency(gameDirectory, latency);
        } catch (IOException failure) {
            LoggerFactory.getLogger("luciora").warn("Cannot save presentation latency; applying it for this session", failure);
        }
        backend.latency = latency;
        if (backend.activeSurface != null)
            backend.activeSurface.updatePresentationPolicy();
    }
    private IdentityHashMap<RenderPipeline, Set<LucioraPipeline>> compiledPipelines = new IdentityHashMap<>();
    public CommandTape currentBatch() {
        return backend.encoder.tape();
    }

    public void recordWorldNode(RenderPassDescriptor main, GpuTextureView outline, WorldFrameData view,
                                int flags, Runnable stages) {
        backend.encoder.recordWorldNode(main, outline, view, flags, stages);
    }

    public RenderPassDescriptor activeWorldMain() {
        return backend.encoder.activeWorldMain();
    }

    public static final ScopedValue<Boolean> WORLD_STAGE = ScopedValue.newInstance();

    public RenderPass openWorldStage() {
        return openWorldStage(backend.encoder.activeWorldMain());
    }

    public RenderPass openWorldStage(RenderPassDescriptor target) {
        return ScopedValue.where(WORLD_STAGE, true).call(() -> encoder.createRenderPass(target));
    }
    public NativeRenderer nativeRenderer() {
        return backend.renderer;
    }
    public void setActiveWorldRenderer(String id) {
        encoder.submit();
        applyWorldRenderer(id);
        preferredRenderPipeline = id;
    }
    private void applyWorldRenderer(String id) {
        backend.renderer.setActiveWorldRenderer(id);
        try {
            backend.renderer.configureWorldRenderer(id, "luciora:urp".equals(id) ? urpConfig : config.rendererConfig(id));
        } catch (RuntimeException failure) {
            backend.renderer.setActiveWorldRenderer(activeRenderPipeline);
            throw failure;
        }
        activeRenderPipeline = id;
        hdrPipeline = "luciora:urp".equals(id);
    }
    public NativeEnvironment.Backend backend() {
        return backend.runtime.backend();
    }
    public boolean supportsInstanced(RenderPipeline pipeline, String mode) {
        var compiled = compiledPipelines.get(pipeline);
        return compiled != null && compiled.stream().allMatch(value -> value.supportsInstanced(mode));
    }
    private static LucioraRenderPassBackend recorder(RenderPass pass) {
        if (!(pass instanceof FrontendRenderPass frontend))
            return null;
        if (frontend.isClosed)
            throw new IllegalStateException("Render pass is closed");
        return frontend.backend instanceof LucioraRenderPassBackend recorder ? recorder : null;
    }
    public static CommandTape activeTape(RenderPass pass) {
        var recorder = recorder(pass);
        if (recorder == null)
            throw new IllegalArgumentException("Invalid Luciora render pass");
        return recorder.tape();
    }
    public static void markWorldQueue(RenderPass pass, int queue) {
        var recorder = recorder(pass);
        if (recorder != null && recorder.tape().collectingWorldDraws())
            recorder.tape().setWorldQueue(queue);
    }
    public static boolean recordInstancedGeometry(RenderPass pass, String mode, long uploadOffset, int instanceCount, int instanceStride,
                                                  int[] runMeshIds, int[] runFirstInstances, int[] runInstanceCounts, int runCount) {
        var recorder = recorder(pass);
        if (recorder == null)
            return false;
        return recorder.instancedGeometry(mode, uploadOffset, instanceCount, instanceStride, runMeshIds, runFirstInstances, runInstanceCounts, runCount);
    }
    public CommandTape.TerrainView captureTerrain(LevelRenderer level) {
        if (terrain == null)
            throw new IllegalStateException("No world resources attached");
        return terrain.capture(level, backend.renderer, currentBatch(), needsTerrainIds);
    }
    public static boolean hasResidentTerrain(CompiledRenderPipeline compiled) {
        return supportsInstanced(compiled, "terrain");
    }
    public static boolean supportsInstanced(CompiledRenderPipeline compiled, String mode) {
        return compiled instanceof FrontendRenderPipeline frontend &&
            frontend.backendRenderPipeline() instanceof LucioraPipeline pipeline && pipeline.supportsInstanced(mode);
    }
    public static void recordTerrainStage(RenderPass pass, CommandTape.TerrainView view, int stage,
                                          TextureViewAndSampler atlas, TextureViewAndSampler light,
                                          boolean useOverride) {
        var recorder = recorder(pass);
        if (recorder == null)
            throw new IllegalArgumentException("Invalid terrain render pass");
        recorder.terrain(view, stage, atlas, light, useOverride);
    }
    public LucioraGpuDevice(NativeRuntime runtime, NativeRenderer renderer, boolean debug) {
        this(runtime, renderer, debug, Path.of("."));
    }
    public LucioraGpuDevice(NativeRuntime runtime, NativeRenderer renderer, boolean debug, Path gameDirectory) {
        this(runtime, renderer, debug, gameDirectory, null, LucioraConfig.DEFAULT);
    }

    LucioraGpuDevice(NativeRuntime runtime, NativeRenderer renderer, boolean debug, Path gameDirectory,
                     Supplier<WorldResources> worldResources, LucioraConfig config) {
        this.gameDirectory = gameDirectory;
        this.config = config;
        urpConfig = config.rendererConfig("luciora:urp");
        var settings = urpSettings();
        urpShadows = !settings.has("shadowResolution") || settings.get("shadowResolution").getAsInt() != 0;
        activeRenderPipeline = config.renderPipeline();
        hdrPipeline = "luciora:urp".equals(activeRenderPipeline);
        preferredRenderPipeline = activeRenderPipeline;
        activePacks = ShaderPackReloader.Snapshot.of(List.of(renderer.initialSrpPack()));
        programs = new LucioraPrograms(gameDirectory, runtime.environment(), activePacks);
        shaderPacks = new ShaderPackResources(runtime.environment(), gameDirectory, renderer.initialSrpPack());
        backend = new LucioraGpuDeviceBackend(runtime, renderer, debug, config);
        applyHdr(config.hdr());
        terrain = worldResources == null ? null : worldResources.get();
        frontend = new FrontendGpuDevice(backend, new GpuDebugOptions(0, false, debug, false, false, debug));
        encoder = new FrontendCommandEncoder(null, frontend, backend.encoder) {
            @Override
            public RenderPass createRenderPass(RenderPassDescriptor descriptor) {
                if (!WORLD_STAGE.orElse(false) || activeWorldMain() == null)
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
        return backend.createTexture(label, usage, format, w, h, layers, mips);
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
                            if (registry == compiledPipelines && value.logicalTerrainIds)
                                needsTerrainIds = true;
                        }, (key, value) -> {
                            var variants = registry.get(key);
                            if (variants != null && variants.remove(value)) {
                                if (variants.isEmpty())
                                    registry.remove(key);
                                if (registry == compiledPipelines && value.logicalTerrainIds)
                                    refreshTerrainIds();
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
    public void drainClosedTerrain() {
        if (terrain != null)
            terrain.drainClosed(currentBatch());
    }
    public void retireTerrain() {
        if (terrain != null)
            terrain.retire(backend.renderer, currentBatch());
        releaseFrameTargets();
    }
    private void releaseFrameTargets() {
        if (uiTarget != null) {
            var image = uiTarget.texture();
            uiTarget.close();
            image.close();
            uiTarget = null;
        }
    }
    @Override
    public void close() {
        if (terrain != null)
            terrain.close(backend.renderer);
        releaseFrameTargets();
        compiledPipelines.clear();
        backend.close();
    }
}
