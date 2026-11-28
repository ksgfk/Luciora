package dev.raynium.client.renderpearl;

import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.commands.GpuQueryPool;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.device.DeviceInfo;
import com.mojang.renderpearl.api.device.GpuDevice;
import com.mojang.renderpearl.api.device.GpuSurface;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.pipeline.PolygonMode;
import com.mojang.renderpearl.api.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.pipeline.ShaderSource;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuSampler;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import com.mojang.renderpearl.frontend.FrontendCommandEncoder;
import com.mojang.renderpearl.frontend.FrontendRenderPass;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import com.mojang.renderpearl.util.TextureViewAndSampler;
import dev.raynium.bridge.NativeBuffer;
import dev.raynium.bridge.NativeEnvironment;
import dev.raynium.bridge.NativeRenderer;
import dev.raynium.bridge.NativeRuntime;
import dev.raynium.bridge.NativeShaderPack;
import dev.raynium.client.pipeline.WorldAttachment;
import dev.raynium.client.pipeline.WorldViewState;
import dev.raynium.client.pipeline.RenderPassEvent;
import dev.raynium.client.pipeline.WorldDrawMetadata;
import dev.raynium.client.terrain.RetainedTerrain;
import dev.raynium.client.terrain.TerrainCapture;
import dev.raynium.client.world.RetainedModelManager;
import java.nio.ByteBuffer;
import java.nio.file.Path;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import java.util.OptionalDouble;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.Executor;
import java.util.function.BooleanSupplier;
import java.util.function.Consumer;
import java.util.function.Supplier;
import net.minecraft.client.renderer.LevelRenderer;
import org.slf4j.LoggerFactory;
public final class RayniumGpuDevice implements GpuDevice, AutoCloseable {
    private final RayniumGpuDeviceBackend backend;
    private final RayniumPrograms programs;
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
    private final RetainedTerrain terrain = new RetainedTerrain();
    // The bundled catalog has 192 registered required/optional pipelines before custom additions.
    private static final int EXPECTED_COMPILED_PIPELINES = 192;
    private IdentityHashMap<RenderPipeline, RayniumPipeline> compiledPipelines = new IdentityHashMap<>(EXPECTED_COMPILED_PIPELINES);
    public CommandTape currentBatch() {
        return backend.encoder.tape();
    }

    /** Borrows a reusable pass for the callback. Its draws can be replayed until this batch is submitted. */
    public CommandTape.WorldDrawStream collectWorldDraws(RenderPass.RenderArea area, Consumer<RenderPass> draws) {
        return backend.encoder.collectWorldDraws(backend, area, draws);
    }
    public void recordWorldFrame(RenderPassDescriptor main, Runnable stages) {
        recordWorldFrame(main, Map.of(), stages);
    }
    public void recordWorldFrame(RenderPassDescriptor main, Map<WorldAttachment, GpuTexture> attachments, Runnable stages) {
        recordWorldFrame(main, attachments, null, stages);
    }
    public void recordWorldFrame(RenderPassDescriptor main, Map<WorldAttachment, GpuTexture> attachments, WorldViewState view, Runnable stages) {
        recordWorldFrame(main, attachments, view, null, true, stages);
    }
    public void recordWorldFrame(RenderPassDescriptor main, Map<WorldAttachment, GpuTexture> attachments, WorldViewState view,
                                 RenderPassEvent.Timeline events, boolean finalGroup, Runnable stages) {
        backend.encoder.recordWorldFrame(main, Map.copyOf(attachments), view, events, finalGroup, stages);
    }
    public void advanceWorldEvent(RenderPassEvent event) { backend.encoder.advanceWorldEvent(event.value()); }
    public RenderPassDescriptor activeWorldMain() { return backend.encoder.activeWorldMain(); }

    /** A deferred world attachment uses the same render area as the main world view. */
    public RenderPass openWorldStage(Supplier<RenderPassDescriptor> target) {
        return backend.encoder.openWorldStage(backend, target, null);
    }

    public RenderPass openWorldStage(RenderPassDescriptor target) {
        return backend.encoder.openWorldStage(backend, () -> target, target.renderArea());
    }
    public NativeRenderer nativeRenderer() {
        return backend.renderer;
    }
    public void setActiveWorldRenderer(String id) {
        encoder.submit();
        backend.renderer.setActiveWorldRenderer(id);
    }
    public NativeEnvironment.Backend backend() {
        return backend.runtime.backend();
    }
    public boolean supportsInstanced(RenderPipeline pipeline, String mode) {
        var compiled = compiledPipelines.get(pipeline);
        return compiled != null && compiled.supportsInstanced(mode);
    }
    private static RayniumRenderPassBackend recorder(RenderPass pass) {
        if (!(pass instanceof FrontendRenderPass frontend))
            return null;
        if (frontend.isClosed)
            throw new IllegalStateException("Render pass is closed");
        return frontend.backend instanceof RayniumRenderPassBackend recorder ? recorder : null;
    }
    public static CommandTape activeTape(RenderPass pass) {
        var recorder = recorder(pass);
        if (recorder == null)
            throw new IllegalArgumentException("Invalid Raynium render pass");
        return recorder.tape();
    }
    public static void markWorldQueue(RenderPass pass, WorldDrawMetadata metadata) {
        var recorder = recorder(pass);
        if (recorder != null && recorder.tape().collectingWorldDraws()) recorder.tape().setWorldDrawMetadata(metadata);
    }
    public static boolean recordInstancedGeometry(RenderPass pass, String mode, long uploadOffset, int instanceCount, int instanceStride,
                                                  int[] runMeshIds, int[] runFirstInstances, int[] runInstanceCounts, int runCount) {
        var recorder = recorder(pass);
        if (recorder == null)
            return false;
        return recorder.instancedGeometry(mode, uploadOffset, instanceCount, instanceStride, runMeshIds, runFirstInstances, runInstanceCounts, runCount);
    }
    public CommandTape.TerrainView captureTerrain(LevelRenderer level) {
        return terrain.capture(level, backend.renderer, currentBatch());
    }
    public static void recordTerrain(RenderPass pass, CommandTape.TerrainView view, int stage,
                                     TextureViewAndSampler atlas, TextureViewAndSampler light, GpuTextureView... inputs) {
        if (inputs.length != (stage == 4 ? 1 : stage == 5 ? 3
                                                          : 0))
            throw new IllegalArgumentException("Invalid terrain stage inputs");
        recordTerrainStage(pass, view, stage, atlas, light, inputs.length > 0 ? inputs[0] : null,
                           inputs.length == 3 ? inputs[1] : null, inputs.length == 3 ? inputs[2] : null);
    }
    public static boolean hasResidentTerrain(CompiledRenderPipeline compiled) {
        return compiled instanceof FrontendRenderPipeline frontend &&
               frontend.backendRenderPipeline() instanceof RayniumPipeline pipeline && pipeline.supportsInstanced("terrain");
    }
    public static void recordTerrainStage(RenderPass pass, CommandTape.TerrainView view, int stage,
                                          TextureViewAndSampler atlas, TextureViewAndSampler light,
                                          GpuTextureView bounds, GpuTextureView transmittance0, GpuTextureView transmittance1) {
        recordTerrainStage(pass, view, stage, atlas, light, bounds, transmittance0, transmittance1, false);
    }
    public static void recordTerrainStage(RenderPass pass, CommandTape.TerrainView view, int stage,
                                          TextureViewAndSampler atlas, TextureViewAndSampler light,
                                          GpuTextureView bounds, GpuTextureView transmittance0, GpuTextureView transmittance1, boolean useOverride) {
        var recorder = recorder(pass);
        if (recorder == null)
            throw new IllegalArgumentException("Invalid terrain render pass");
        recorder.terrain(view, stage, atlas, light, bounds, transmittance0, transmittance1, useOverride);
    }
    public RayniumGpuDevice(NativeRuntime runtime, NativeRenderer renderer, boolean debug) {
        this(runtime, renderer, debug, Path.of("."));
    }
    public RayniumGpuDevice(NativeRuntime runtime, NativeRenderer renderer, boolean debug, Path gameDirectory) {
        activePacks = ShaderPackReloader.Snapshot.of(List.of(renderer.initialSrpPack()));
        programs = new RayniumPrograms(gameDirectory, runtime.environment(), activePacks);
        shaderPacks = new ShaderPackResources(runtime.environment(), gameDirectory);
        backend = new RayniumGpuDeviceBackend(runtime, renderer, debug);
        TerrainCapture.invalidate();
        TerrainCapture.activate(true);
        encoder = new FrontendCommandEncoder(null, backend, backend.encoder) {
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
    public GpuSurface createSurface(long window, BooleanSupplier iconified) {
        return backend.createSurface(window, iconified).frontend();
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
    public CompletableFuture<CompiledRenderPipeline.Pending> compilePipeline(RenderPipeline pipeline, ShaderSource source, Executor executor) {
        if (pipeline.getPolygonMode() == PolygonMode.WIREFRAME && !backend.info.features().wireframeFillMode()) {
            LoggerFactory.getLogger("raynium").warn("Wireframe pipeline unavailable on this device: {}", pipeline.getLocation());
            return CompletableFuture.completedFuture(CompiledRenderPipeline.Pending.NULL);
        }
        return CompletableFuture.supplyAsync(() -> {
            try {
                int pushBytes = pipeline.pushConstantSize();
                if (pushBytes < 0 || pushBytes % 4 != 0 || pushBytes > backend.maxPushBytes)
                    throw new IllegalArgumentException("Unsupported push constant range " + pushBytes);
                var reload = ShaderOrigins.reload(source);
                var packs = reload != null && reload.packs() != null ? reload.packs() : activePacks;
                var prepared = programs.prepare(pipeline, source, packs);
                return () -> {
                    backend.renderer.checkOpen();
                    var registry = reload != null && reload.packs() != null ? reload.pipelines() : compiledPipelines;
                    try {
                        return RayniumPipeline.register(backend.renderer, pipeline, prepared, registry::put, registry::remove);
                    } catch (RuntimeException failure) {
                        LoggerFactory.getLogger("raynium").error("Cannot register pipeline {}", pipeline.getLocation(), failure);
                        return null;
                    }
                };
            } catch (RuntimeException failure) {
                LoggerFactory.getLogger("raynium").error("Cannot prepare pipeline {}", pipeline.getLocation(), failure);
                return CompiledRenderPipeline.Pending.NULL;
            }
        }, executor);
    }
    public void retireTerrain() {
        TerrainCapture.invalidate();
        terrain.retire();
    }
    @Override
    public void close() {
        terrain.retire();
        TerrainCapture.activate(false);
        RetainedModelManager.onDeviceClose(backend.renderer);
        compiledPipelines.clear();
        backend.close();
    }
}
