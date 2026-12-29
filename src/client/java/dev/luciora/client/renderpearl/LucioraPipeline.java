package dev.luciora.client.renderpearl;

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
import dev.luciora.client.rhi.NativeRenderer;
import dev.luciora.client.rhi.NativeTexture;
import it.unimi.dsi.fastutil.ints.IntArrayList;
import it.unimi.dsi.fastutil.objects.Object2IntOpenHashMap;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.List;
import java.util.concurrent.CompletableFuture;
import java.util.function.BiConsumer;
import java.util.function.Consumer;
import org.slf4j.LoggerFactory;

final class LucioraPipeline implements BackendRenderPipeline, CanvasPolicy.PipelineHandle {
    final NativeRenderer owner;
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
    private final CanvasVetoReason canvasVeto;
    private final LucioraPrograms.Preparation prepared;
    private final LucioraPipeline zeroBase;
    private CompletableFuture<ShaderProgramCache.Artifact> derived;
    private final long[] linear = new long[2];
    private String canvasFailure;
    private int recording;
    long lastRetainedTapeId;
    private boolean closed;

    private LucioraPipeline(NativeRenderer owner, RenderPipeline pipeline, Layout layout, Consumer<LucioraPipeline> onClose) {
        var baseIndices = layout.indices;
        this.owner = owner;
        this.location = pipeline.getLocation().toString();
        this.canvasVeto = CanvasPolicy.evaluate(pipeline);
        this.prepared = layout.prepared;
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
        alphaMode = blended ? 2 : cutout ? 1 : 0;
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
                    variant = new LucioraPipeline(owner, pipeline, layout.zeroBase, null);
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

    static FrontendRenderPipeline register(NativeRenderer owner, RenderPipeline pipeline, RenderPassLayout.Subpass subpass, Layout layout, BiConsumer<RenderPipeline, LucioraPipeline> onRegister, BiConsumer<RenderPipeline, LucioraPipeline> onRelease) {
        long started = System.nanoTime();
        var backend = new LucioraPipeline(owner, pipeline, layout, onRelease == null ? null : value -> onRelease.accept(pipeline, value));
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
        return canvasFailure;
    }

    @Override
    public long linear(boolean instanced) {
        int slot = instanced ? 1 : 0;
        if (linear[slot] != 0 || canvasFailure != null) {
            return linear[slot];
        }
        if (prepared.canvas() == null) {
            canvasFailure = "unsupported blend or output layout";
            return 0;
        }
        if (derived == null) {
            derived = CompletableFuture.supplyAsync(prepared.canvas());
        }
        if (!derived.isDone()) {
            return 0;
        }
        try {
            var artifact = derived.join();
            var program = instanced ? artifact.companion() : artifact.program();
            var pass = program.material();
            var source = instanced ? prepared.instanced().words() : prepared.words();
            int[] words = Arrays.copyOf(source, source.length + 9);
            words[8] = 2;
            words[source.length - 9] = NativeTexture.Format.RGBA16F.ordinal();
            words[source.length] = NativeTexture.Format.R8.ordinal();
            words[source.length + 1] = 1;
            linear[slot] = owner.registerMaterialPipeline(artifact.pack(), pass.shader(), pass.mode(), program.program(), pass.mask(), words);
            return linear[slot];
        } catch (RuntimeException unsupported) {
            var cause = unsupported;
            while (cause.getCause() instanceof RuntimeException inner) {
                cause = inner;
            }
            canvasFailure = cause.toString();
            return 0;
        }
    }

    private void destroyNative() {
        if (zeroBase != null) {
            zeroBase.close();
        }
        for (long variant : linear) {
            if (variant != 0) {
                owner.destroyPipeline(variant);
            }
        }
        owner.destroyPipeline(handle);
        if (instancedHandle != 0)
            owner.destroyPipeline(instancedHandle);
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
        if (onClose != null)
            onClose.accept(this);
        if (recording == 0)
            destroyNative();
    }
}
