package dev.luciora.client.renderpearl;

import com.google.common.util.concurrent.ExecutionError;
import com.google.common.util.concurrent.UncheckedExecutionException;
import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.BlendFunction;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.pipeline.PolygonMode;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.backend.api.BackendRenderPipeline;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import dev.luciora.client.SceneResources;
import dev.luciora.client.WorldScene;
import dev.luciora.client.renderpearl.CanvasPolicy.CanvasVetoReason;
import dev.luciora.client.renderpearl.LucioraGpuDevice.CanvasPrewarmer;
import dev.luciora.client.renderpearl.LucioraGpuDevice.CanvasPrewarmer.PrewarmScope;
import dev.luciora.client.rhi.NativeProgram;
import dev.luciora.client.rhi.NativeRenderer;
import dev.luciora.client.rhi.NativeTexture;
import it.unimi.dsi.fastutil.ints.IntArrayList;
import it.unimi.dsi.fastutil.objects.Object2IntOpenHashMap;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.List;
import java.util.Objects;
import java.util.concurrent.ExecutionException;
import java.util.function.BiConsumer;
import java.util.function.Consumer;
import org.slf4j.LoggerFactory;

final class LucioraPipeline implements BackendRenderPipeline, CanvasPolicy.PipelineHandle {
    interface LinearPipelineOps {
        long registerMaterialPipeline(NativeProgram pack, String shader, String mode, String program, long mask, int[] words);

        void destroyPipeline(long handle);
    }

    record CanvasDerivation(PrewarmScope scope, ShaderProgramCache.Artifact artifact, Throwable failure) {}

    final NativeRenderer owner;
    private final LinearPipelineOps linearOps;
    final long handle;
    final long instancedHandle;
    final String instancedMode;
    final List<LucioraPrograms.Route> instancedRoutes;
    final int[] instancedUniformMap;
    final int pushBytes;
    final int vertexMask;
    final List<LucioraPrograms.Route> routes;
    final int uniformCount;
    private final int terrainLayer;
    final int skyRoute;
    final int cloudsRoute;
    final int cloudsDepthRoute;
    final int waterRoute;
    final boolean extendedColor;
    final int atlasRoute;
    final int lightRoute;
    final int overlayRoute;
    final int alphaMode;
    final float alphaCutoff;
    final PrimitiveTopology topology;
    private final Consumer<LucioraPipeline> onClose;
    final String location;
    final boolean uiBlend;
    final boolean crumblingOverlay;
    private final CanvasVetoReason canvasVeto;
    private final LucioraPrograms.Preparation prepared;
    private final LucioraPipeline zeroBase;
    private CanvasPrewarmer prewarmer;
    private PrewarmScope prewarmScope;
    private boolean prewarmDispatched;
    private volatile boolean prewarmCancelled;
    private volatile CanvasDerivation pendingCanvasDerivation;
    private final long[] linear = new long[2];
    private String canvasFailure;
    private String instancedCanvasFailure;
    private boolean lastLookupInstanced;
    private int recording;
    long lastRetainedTapeId;
    private volatile boolean closed;

    private LucioraPipeline(NativeRenderer owner, RenderPipeline pipeline, Layout layout, Consumer<LucioraPipeline> onClose, CanvasPrewarmer prewarmer, PrewarmScope prewarmScope) {
        var baseIndices = layout.indices;
        this.owner = owner;
        this.linearOps = null;
        this.location = pipeline.getLocation().toString();
        this.prepared = layout.prepared;
        this.crumblingOverlay = prepared.crumblingOverlay() && CanvasPolicy.isCrumblingOverlayState(pipeline);
        this.canvasVeto = CanvasPolicy.evaluate(pipeline, this.crumblingOverlay);
        uiBlend = layout.uiBlend;
        this.topology = pipeline.getPrimitiveTopology();
        this.pushBytes = pipeline.pushConstantSize();
        vertexMask = layout.vertexMask;
        this.routes = prepared.routes();
        var shader = pipeline.getShaders().get(ShaderType.VERTEX).toString();
        boolean packed = shader.equals("minecraft:core/terrain") && pipeline.getLocation().getNamespace().equals("minecraft");
        atlasRoute = resourceRoute(baseIndices.getInt("Sampler0"));
        overlayRoute = resourceRoute(baseIndices.getInt("Sampler1"));
        lightRoute = resourceRoute(baseIndices.getInt("Sampler2"));
        var colors = pipeline.getColorTargetStates();
        boolean terrain = packed && prepared.trusted() && atlasRoute >= 0 && lightRoute >= 0 && pipeline.getDepthStencilState() != null && pipeline.getDepthStencilState().writeDepth() && colors.size() == 1 && colors.getFirst() != null;
        String cutoutValue = pipeline.getShaderDefines().values().get("ALPHA_CUTOUT");
        boolean cutout = cutoutValue != null || shader.endsWith("_cutout");
        boolean blended = !colors.isEmpty() && colors.getFirst() != null && colors.getFirst().blendFunction().isPresent();
        alphaMode = computeAlphaMode(pipeline);
        float parsedCutoff = cutout ? 0.5f : blended ? 0.1f : 0.0f;
        if (cutoutValue != null) {
            try {
                float value = Float.parseFloat(cutoutValue);
                if (Float.isFinite(value)) {
                    parsedCutoff = value;
                }
            } catch (NumberFormatException ignored) {
                // Keep default cutoff when the shader define is symbolic or non-numeric.
            }
        }
        alphaCutoff = parsedCutoff;
        extendedColor = pipeline.getShaderDefines().flags().contains("C_EXTENDED_TERRAIN_VERTEX_COLORS") || pipeline.getShaderDefines().values().containsKey("C_EXTENDED_TERRAIN_VERTEX_COLORS");
        boolean translucentWireframe = pipeline.getPolygonMode() == PolygonMode.WIREFRAME && "0.1".equals(cutoutValue) && colors.getFirst().blendFunction().isEmpty();
        if (terrain && (BlendFunction.TRANSLUCENT.equals(colors.getFirst().blendFunction().orElse(null)) || translucentWireframe)) {
            terrainLayer = 3;
        } else if (terrain && colors.getFirst().blendFunction().isEmpty()) {
            terrainLayer = cutout ? 2 : 1;
        } else {
            terrainLayer = 0;
        }
        skyRoute = resourceRoute(baseIndices.getInt("SkySampler"));
        cloudsRoute = resourceRoute(baseIndices.getInt("CloudsSampler"));
        cloudsDepthRoute = resourceRoute(baseIndices.getInt("CloudsDepthSampler"));
        waterRoute = resourceRoute(baseIndices.getInt("WaterMaskSampler"));
        this.uniformCount = baseIndices.size();
        this.onClose = onClose;
        long primary = 0;
        long resident = 0;
        try {
            primary = layout.primary.register();
            var inst = prepared.instanced();
            instancedUniformMap = layout.remap;
            if (layout.resident != null) {
                resident = layout.resident.register();
                instancedMode = inst.mode();
                instancedRoutes = inst.routes();
            } else {
                instancedMode = null;
                instancedRoutes = List.of();
            }
            handle = primary;
            instancedHandle = resident;
            LucioraPipeline variant = null;
            if (layout.zeroBase != null) {
                try {
                    variant = new LucioraPipeline(owner, pipeline, layout.zeroBase, null, prewarmer, prewarmScope);
                } catch (RuntimeException failure) {
                    LoggerFactory.getLogger("luciora").warn("Cannot register zero-base variant for {}", location, failure);
                }
            }
            zeroBase = variant;
        } catch (RuntimeException | Error failure) {
            if (resident != 0)
                owner.destroyPipeline(resident);
            if (primary != 0)
                owner.destroyPipeline(primary);
            throw failure;
        }
        attachCanvasPrewarmer(prewarmer, prewarmScope);
    }

    private LucioraPipeline(
        RenderPipeline pipeline,
        LucioraPrograms.Preparation prepared,
        long handle,
        long instancedHandle,
        LucioraPipeline zeroBase,
        LinearPipelineOps linearOps,
        CanvasPrewarmer prewarmer,
        PrewarmScope prewarmScope
    ) {
        this.owner = null;
        this.linearOps = Objects.requireNonNull(linearOps, "linearOps");
        this.handle = handle;
        this.instancedHandle = instancedHandle;
        var inst = prepared.instanced();
        this.instancedMode = instancedHandle != 0L && inst != null ? inst.mode() : null;
        this.instancedRoutes = instancedHandle != 0L && inst != null ? inst.routes() : List.of();
        this.instancedUniformMap = new int[0];
        this.pushBytes = pipeline.pushConstantSize();
        this.vertexMask = 0;
        this.routes = prepared.routes();
        this.uniformCount = prepared.uniforms().size();
        this.terrainLayer = 0;
        this.skyRoute = -1;
        this.cloudsRoute = -1;
        this.cloudsDepthRoute = -1;
        this.waterRoute = -1;
        this.extendedColor = false;
        this.atlasRoute = -1;
        this.lightRoute = -1;
        this.overlayRoute = -1;
        this.alphaMode = computeAlphaMode(pipeline);
        this.alphaCutoff = 0.0F;
        this.topology = pipeline.getPrimitiveTopology();
        this.onClose = null;
        this.location = pipeline.getLocation().toString();
        this.uiBlend = false;
        this.prepared = Objects.requireNonNull(prepared, "prepared");
        this.crumblingOverlay = prepared.crumblingOverlay() && CanvasPolicy.isCrumblingOverlayState(pipeline);
        this.canvasVeto = CanvasPolicy.evaluate(pipeline, this.crumblingOverlay);
        this.zeroBase = zeroBase;
        attachCanvasPrewarmer(prewarmer, prewarmScope);
    }

    private static int computeAlphaMode(RenderPipeline pipeline) {
        var colors = pipeline.getColorTargetStates();
        if (!colors.isEmpty() && colors.getFirst() != null && colors.getFirst().blendFunction().isPresent()) {
            return 2;
        }
        var vertex = pipeline.getShaders().get(ShaderType.VERTEX);
        String shader = vertex == null ? "" : vertex.toString();
        String cutoutValue = pipeline.getShaderDefines().values().get("ALPHA_CUTOUT");
        return (cutoutValue != null || shader.endsWith("_cutout")) ? 1 : 0;
    }

    static LucioraPipeline createForTest(
        RenderPipeline pipeline,
        LucioraPrograms.Preparation prepared,
        long handle,
        long instancedHandle,
        LucioraPipeline zeroBase,
        LinearPipelineOps linearOps,
        CanvasPrewarmer prewarmer,
        PrewarmScope prewarmScope
    ) {
        return new LucioraPipeline(pipeline, prepared, handle, instancedHandle, zeroBase, linearOps, prewarmer, prewarmScope);
    }

    private static long registered;
    private static long registrationNs;

    public static String registrationStats() {
        return "pipelines=" + registered + " registerNs=" + registrationNs;
    }

    record Layout(LucioraPrograms.Preparation prepared, Object2IntOpenHashMap<String> indices, IntArrayList slots, List<CompiledRenderPipeline.CreateInfo.Uniform> uniforms, int[] remap, int vertexMask, boolean uiBlend, NativeRenderer.PipelineRegistration primary, NativeRenderer.PipelineRegistration resident, Layout zeroBase) {}

    static Layout prepare(NativeRenderer owner, RenderPipeline pipeline, RenderPassLayout.Subpass subpass, LucioraPrograms.Preparation prepared, Layout zeroBase) {
        var indices = new Object2IntOpenHashMap<String>(prepared.uniforms().size());
        indices.defaultReturnValue(-1);
        for (var name : prepared.uniforms())
            indices.put(name, indices.size());
        var bindings = pipeline.getVertexFormatBindings();
        var slots = new IntArrayList(bindings.size());
        int vertexMask = 0;
        for (int i = 0; i < bindings.size(); ++i) {
            if (bindings.get(i) != null) {
                slots.add(i);
                vertexMask |= 1 << i;
            }
        }
        boolean uiBlend = CanvasPolicy.accepts(pipeline) && pipeline.getColorTargetStates().getFirst().blendFunction().filter(BlendFunction.TRANSLUCENT::equals).isPresent();
        var uniforms = new ArrayList<CompiledRenderPipeline.CreateInfo.Uniform>(indices.size());
        for (var uniform : BindGroupLayout.flattenUniforms(pipeline.getBindGroupLayouts())) {
            int index = indices.getInt(uniform.name());
            if (index >= 0)
                uniforms.add(new CompiledRenderPipeline.CreateInfo.Uniform(uniform.name(), prepared.routes().get(index).inputAttachment(), index, uniform.type(), uniform.gpuFormat()));
        }
        uniforms.sort(Comparator.comparingInt(CompiledRenderPipeline.CreateInfo.Uniform::binding));
        var pass = prepared.material();
        var primary = owner.prepareMaterialPipeline(prepared.pack(), pass.shader(), pass.mode(), prepared.name(), pass.mask(), prepared.words(), subpass);
        var inst = prepared.instanced();
        NativeRenderer.PipelineRegistration resident = null;
        int[] remap = new int[0];
        if (inst != null) {
            int[] map = inst.uniforms().stream().mapToInt(indices::getInt).toArray();
            if (Arrays.stream(map).allMatch(index -> index >= 0)) {
                remap = map;
                resident = owner.prepareMaterialPipeline(prepared.pack(), inst.pass().shader(), inst.pass().mode(), inst.name(), inst.pass().mask(), inst.words(), subpass);
            }
        }
        return new Layout(prepared, indices, slots, uniforms, remap, vertexMask, uiBlend, primary, resident, zeroBase);
    }

    static FrontendRenderPipeline register(NativeRenderer owner, RenderPipeline pipeline, RenderPassLayout.Subpass subpass, Layout layout, CanvasPrewarmer prewarmer, PrewarmScope prewarmScope, BiConsumer<RenderPipeline, LucioraPipeline> onRegister, BiConsumer<RenderPipeline, LucioraPipeline> onRelease) {
        long started = System.nanoTime();
        var backend = new LucioraPipeline(owner, pipeline, layout, onRelease == null ? null : value -> onRelease.accept(pipeline, value), prewarmer, prewarmScope);
        if (onRegister != null)
            onRegister.accept(pipeline, backend);
        var compiled = new FrontendRenderPipeline(pipeline.getLocation().toString(), backend, layout.slots, layout.indices, layout.uniforms, pipeline.getColorTargetStates(), pipeline.getDepthStencilState() != null, pipeline.pushConstantSize(), subpass);
        SceneResources.compiled(compiled, pipeline.getDepthStencilState());
        registrationNs += System.nanoTime() - started;
        registered++;
        return compiled;
    }

    int terrainLayer() {
        return terrainLayer;
    }

    int managedLayer(int kind) {
        if ((kind != 3 && kind != 1) || terrainLayer == 0 || !WorldScene.managedTerrain())
            return 0;
        if (kind == 1 && WorldScene.indirectTerrain())
            return 0;
        return terrainLayer == 3 && !WorldScene.orderedTerrain() ? 0 : terrainLayer;
    }

    private int resourceRoute(int index) {
        if (index < 0) {
            return -1;
        }
        var route = routes.get(index);
        return route.binding() | (route.group() << 16);
    }

    boolean supportsInstanced(String mode) {
        return !closed && instancedHandle != 0 && mode.equals(instancedMode);
    }

    void retain() {
        if (closed)
            throw new IllegalStateException("Pipeline is closed");
        ++recording;
    }

    void release() {
        if (--recording == 0 && closed)
            destroyNative();
    }

    boolean hasZeroBaseVariant() {
        return zeroBase != null;
    }

    long zeroBaseHandle(long original) {
        if (original == handle) {
            return zeroBase.handle;
        }
        if (original != 0 && original == linear[0]) {
            long variant = zeroBase.linear(false);
            if (variant != 0) {
                return variant;
            }
        }
        return original;
    }

    boolean canWrap() {
        return wrapVeto() == CanvasVetoReason.NONE;
    }

    @Override
    public String pipelineLocation() {
        return location;
    }

    @Override
    public CanvasVetoReason wrapVeto() {
        if (canvasVeto != CanvasVetoReason.NONE) {
            return canvasVeto;
        }
        return prepared.canvas() != null ? CanvasVetoReason.NONE : CanvasVetoReason.SHADER_FAILED;
    }

    @Override
    public String canvasFailure() {
        if (canvasFailure != null) {
            return canvasFailure;
        }
        return (linear[0] != 0L || lastLookupInstanced) ? instancedCanvasFailure : null;
    }

    private void attachCanvasPrewarmer(CanvasPrewarmer scheduler, PrewarmScope scope) {
        this.prewarmer = scheduler;
        this.prewarmScope = scope;
        if (scheduler == null || closed || prewarmCancelled || prepared.canvas() == null) {
            return;
        }
        dispatchCanvasPrewarm(scheduler, scope);
    }

    private void dispatchCanvasPrewarm(CanvasPrewarmer scheduler, PrewarmScope scope) {
        if (prewarmDispatched || closed || prewarmCancelled || prepared.canvas() == null) {
            return;
        }
        prewarmDispatched = scheduler.submit(this, prepared.canvas(), scope);
    }

    void cancelCanvasPrewarm() {
        prewarmCancelled = true;
        pendingCanvasDerivation = null;
        if (zeroBase != null) {
            zeroBase.cancelCanvasPrewarm();
        }
    }

    boolean isCanvasPrewarmCancelled() {
        return closed || prewarmCancelled;
    }

    void publishCanvasDerivation(CanvasDerivation derivation) {
        if (closed || prewarmCancelled) {
            return;
        }
        pendingCanvasDerivation = derivation;
    }

    boolean installCanvasDerivation(CanvasDerivation derivation, CanvasPrewarmer source) {
        if (derivation == null || closed || prewarmCancelled) {
            return false;
        }
        if (source != null && source.isStale(derivation.scope())) {
            clearPendingDerivation(derivation);
            return false;
        }
        if (source != null && !source.canInstall(derivation.scope())) {
            return false;
        }
        if (canvasFailure != null) {
            return false;
        }
        if (derivation.failure() != null) {
            canvasFailure = derivation.failure().toString();
            clearPendingDerivation(derivation);
            return false;
        }
        var artifact = derivation.artifact();
        if (artifact == null) {
            canvasFailure = "null canvas artifact";
            clearPendingDerivation(derivation);
            return false;
        }
        boolean registeredAny = false;
        if (linear[0] == 0L) {
            try {
                linear[0] = registerLinearVariant(artifact, false);
                registeredAny = linear[0] != 0L;
            } catch (RuntimeException unsupported) {
                canvasFailure = unwrapFailure(unsupported).toString();
                clearPendingDerivation(derivation);
                return false;
            }
        }
        if (linear[1] == 0L && instancedHandle != 0L && prepared.instanced() != null && instancedCanvasFailure == null) {
            if (artifact.companion() != null) {
                try {
                    linear[1] = registerLinearVariant(artifact, true);
                    registeredAny |= linear[1] != 0L;
                } catch (RuntimeException unsupported) {
                    instancedCanvasFailure = unwrapFailure(unsupported).toString();
                }
            } else {
                instancedCanvasFailure = "missing instanced canvas companion";
            }
        }
        clearPendingDerivation(derivation);
        return registeredAny;
    }

    private void clearPendingDerivation(CanvasDerivation derivation) {
        if (pendingCanvasDerivation == derivation) {
            pendingCanvasDerivation = null;
        }
    }

    private long registerLinearVariant(ShaderProgramCache.Artifact artifact, boolean instanced) {
        var program = instanced ? artifact.companion() : artifact.program();
        if (program == null) {
            throw new IllegalArgumentException(instanced ? "Missing instanced canvas companion program" : "Missing canvas program");
        }
        var instancedPrep = instanced ? prepared.instanced() : null;
        if (instanced && instancedPrep == null) {
            throw new IllegalArgumentException("Missing instanced pipeline preparation");
        }
        var pass = program.material();
        var source = instanced ? instancedPrep.words() : prepared.words();
        if (source.length < 18) {
            throw new IllegalArgumentException("Invalid pipeline state words length " + source.length);
        }
        int[] words = Arrays.copyOf(source, source.length + 9);
        words[8] = 2;
        int color0 = source.length - 9;
        words[color0] = NativeTexture.Format.RGBA16F.ordinal();
        words[source.length] = NativeTexture.Format.R8.ordinal();
        words[source.length + 1] = 1;
        if (crumblingOverlay) {
            // Target 0 (hdrColor): RGB = Zero * Src + SrcColor * DstColor; Alpha = Zero * Src + One * DstAlpha.
            words[color0 + 1] = 15;
            words[color0 + 2] = 1;
            words[color0 + 3] = 0; // ZERO
            words[color0 + 4] = 2; // SRC_COLOR
            words[color0 + 5] = 0; // ADD
            words[color0 + 6] = 0; // ZERO
            words[color0 + 7] = 1; // ONE
            words[color0 + 8] = 0; // ADD
            // Target 1 (reactive): R = max(Src, Dst) so neutral non-crack pixels preserve higher existing reactivity.
            words[source.length + 2] = 1;
            words[source.length + 3] = 1; // ONE
            words[source.length + 4] = 1; // ONE
            words[source.length + 5] = 4; // MAX
            words[source.length + 6] = 1; // ONE
            words[source.length + 7] = 1; // ONE
            words[source.length + 8] = 4; // MAX
        }
        if (linearOps != null) {
            return linearOps.registerMaterialPipeline(artifact.pack(), pass.shader(), pass.mode(), program.program(), pass.mask(), words);
        }
        return owner.registerMaterialPipeline(artifact.pack(), pass.shader(), pass.mode(), program.program(), pass.mask(), words);
    }

    static Throwable unwrapFailure(Throwable unsupported) {
        var cause = unsupported;
        while (cause.getCause() != null && (cause instanceof ExecutionException
            || cause instanceof UncheckedExecutionException
            || cause instanceof ExecutionError
            || cause instanceof RuntimeException)) {
            cause = cause.getCause();
        }
        return cause;
    }

    @Override
    public long linear(boolean instanced) {
        lastLookupInstanced = instanced;
        int slot = instanced ? 1 : 0;
        if (linear[slot] != 0L) {
            return linear[slot];
        }
        if (canvasFailure != null || (instanced && instancedCanvasFailure != null)) {
            return 0L;
        }
        if (closed || prewarmCancelled) {
            return 0L;
        }
        if (instanced && (instancedHandle == 0L || prepared.instanced() == null)) {
            instancedCanvasFailure = "missing instanced canvas companion";
            return 0L;
        }
        if (prepared.canvas() == null) {
            canvasFailure = "unsupported blend or output layout";
            return 0L;
        }
        var ready = pendingCanvasDerivation;
        if (ready != null) {
            if (prewarmer != null && prewarmer.isStale(ready.scope())) {
                pendingCanvasDerivation = null;
            } else if (prewarmer == null || prewarmer.canInstall(ready.scope())) {
                installCanvasDerivation(ready, prewarmer);
                if (linear[slot] != 0L || canvasFailure != null || (instanced && instancedCanvasFailure != null)) {
                    return linear[slot];
                }
            }
        }
        if (!prewarmDispatched && prewarmer != null && !prewarmer.isStale(prewarmScope)) {
            dispatchCanvasPrewarm(prewarmer, prewarmScope);
        }
        return 0L;
    }

    private void destroyHandle(long id) {
        if (linearOps != null) {
            linearOps.destroyPipeline(id);
        } else {
            owner.destroyPipeline(id);
        }
    }

    private void destroyNative() {
        if (zeroBase != null) {
            zeroBase.close();
        }
        for (int i = 0; i < linear.length; ++i) {
            long variant = linear[i];
            if (variant != 0L) {
                linear[i] = 0L;
                destroyHandle(variant);
            }
        }
        if (handle != 0L) {
            destroyHandle(handle);
        }
        if (instancedHandle != 0L) {
            destroyHandle(instancedHandle);
        }
    }

    @Override
    public boolean isClosed() {
        return closed;
    }
    @Override
    public void close() {
        if (closed)
            return;
        closed = true;
        cancelCanvasPrewarm();
        if (onClose != null)
            onClose.accept(this);
        if (recording == 0)
            destroyNative();
    }
}
