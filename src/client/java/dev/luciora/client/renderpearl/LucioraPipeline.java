package dev.luciora.client.renderpearl;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.backend.api.BackendRenderPipeline;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import dev.luciora.client.rhi.NativeRenderer;
import it.unimi.dsi.fastutil.ints.IntArrayList;
import it.unimi.dsi.fastutil.objects.Object2IntOpenHashMap;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.function.BiConsumer;
import java.util.function.Consumer;
import dev.luciora.client.SceneResources;
import net.minecraft.client.renderer.pipeline.RenderPipelines;
final class LucioraPipeline implements BackendRenderPipeline {
    final NativeRenderer owner;
    final long handle;
    final long instancedHandle;
    final String instancedMode;
    final List<LucioraPrograms.Route> instancedRoutes;
    final int[] instancedUniformMap;
    final int pushBytes;
    final int vertexMask;
    final ShaderOrigins.Kind origin;
    final List<LucioraPrograms.Route> routes;
    final int uniformCount;
    final boolean nativeWorldKernel;
    final int terrainLayer;
    final int atlasRoute;
    final int lightRoute;
    final int waterMaskUniform;
    final PrimitiveTopology topology;
    final boolean logicalTerrainIds;
    private final Consumer<LucioraPipeline> onClose;
    private int recording;
    long lastRetainedTapeId;
    private boolean closed;

    private LucioraPipeline(NativeRenderer owner, LucioraPrograms.Preparation prepared, RenderPipeline pipeline,
                            Object2IntOpenHashMap<String> baseIndices, RenderPassLayout.Subpass subpass, Consumer<LucioraPipeline> onClose) {
        this.owner = owner;
        this.topology = pipeline.getPrimitiveTopology();
        this.pushBytes = pipeline.pushConstantSize();
        int slots = 0;
        var formats = pipeline.getVertexFormatBindings();
        for (int i = 0; i < formats.size(); ++i)
            if (formats.get(i) != null)
                slots |= 1 << i;
        vertexMask = slots;
        this.origin = prepared.origin();
        this.routes = prepared.routes();
        var shader = pipeline.getShaders().get(ShaderType.VERTEX).toString();
        boolean packed = shader.equals("minecraft:core/terrain") && pipeline.getLocation().getNamespace().equals("minecraft");
        boolean sodium = shader.equals("sodium:blocks/block_layer_opaque") || shader.equals("sodium:blocks/block_layer_cutout");
        atlasRoute = resourceRoute(baseIndices.getInt(packed ? "Sampler0" : "u_BlockTex"));
        lightRoute = resourceRoute(baseIndices.getInt(packed ? "Sampler2" : "u_LightTex"));
        boolean opaque = pipeline.getDepthStencilState() != null && pipeline.getDepthStencilState().writeDepth()
                && pipeline.getColorTargetStates().size() == 1 && pipeline.getColorTargetStates().getFirst().blendFunction().isEmpty();
        boolean cutout = pipeline.getShaderDefines().values().containsKey("ALPHA_CUTOUT") || shader.endsWith("_cutout");
        terrainLayer = (packed || sodium) && opaque && atlasRoute >= 0 && lightRoute >= 0 ? (cutout ? 2 : 1) : 0;
        nativeWorldKernel = pipeline == RenderPipelines.BLIT_DEPTH_BOUNDS || pipeline == RenderPipelines.OIT_DEPTH_BOUNDS_CULL ||
            pipeline == RenderPipelines.OIT_COMPOSITE || pipeline == RenderPipelines.INTEGRATE_DEPTH;
        waterMaskUniform = baseIndices.getInt("WaterMaskSampler");
        this.uniformCount = baseIndices.size();
        this.onClose = onClose;
        long primary = 0;
        long resident = 0;
        try {
            var material = prepared.pack();
            var pass = prepared.material();
            primary = owner.registerMaterialPipeline(material, pass.shader(), pass.mode(), prepared.name(), pass.mask(), prepared.words(), subpass);

            var inst = prepared.instanced();
            logicalTerrainIds = inst != null && inst.logicalDrawIds();
            int[] map = inst == null ? new int[0] : inst.uniforms().stream().mapToInt(baseIndices::getInt).toArray();
            if (inst != null && Arrays.stream(map).allMatch(index -> index >= 0)) {
                resident = owner.registerMaterialPipeline(material, inst.pass().shader(), inst.pass().mode(), inst.name(),
                                                          inst.pass().mask(), inst.words(), subpass);
                instancedMode = inst.mode();
                instancedRoutes = inst.routes();
                instancedUniformMap = map;
            } else {
                instancedMode = null;
                instancedRoutes = List.of();
                instancedUniformMap = new int[0];
            }
            handle = primary;
            instancedHandle = resident;
        } catch (RuntimeException | Error failure) {
            if (resident != 0)
                owner.destroyPipeline(resident);
            if (primary != 0)
                owner.destroyPipeline(primary);
            throw failure;
        }
    }

    static FrontendRenderPipeline register(NativeRenderer owner, RenderPipeline pipeline, RenderPassLayout.Subpass subpass, LucioraPrograms.Preparation prepared,
                                           BiConsumer<RenderPipeline, LucioraPipeline> onRegister,
                                           BiConsumer<RenderPipeline, LucioraPipeline> onRelease) {
        var indices = new Object2IntOpenHashMap<String>(prepared.uniforms().size());
        indices.defaultReturnValue(-1);
        for (var name : prepared.uniforms())
            indices.put(name, indices.size());
        var backend = new LucioraPipeline(owner, prepared, pipeline, indices, subpass,
            onRelease == null ? null : value -> onRelease.accept(pipeline, value));
        if (onRegister != null)
            onRegister.accept(pipeline, backend);
        var slots = new IntArrayList();
        var bindings = pipeline.getVertexFormatBindings();
        for (int i = 0; i < bindings.size(); ++i)
            if (bindings.get(i) != null)
                slots.add(i);
        var uniforms = new ArrayList<CompiledRenderPipeline.CreateInfo.Uniform>();
        for (var uniform : BindGroupLayout.flattenUniforms(pipeline.getBindGroupLayouts())) {
            int index = indices.getInt(uniform.name());
            if (index >= 0)
                uniforms.add(new CompiledRenderPipeline.CreateInfo.Uniform(uniform.name(), prepared.routes().get(index).inputAttachment(), index, uniform.type(), uniform.gpuFormat()));
        }
        uniforms.sort(java.util.Comparator.comparingInt(CompiledRenderPipeline.CreateInfo.Uniform::binding));
        var compiled = new FrontendRenderPipeline(pipeline.getLocation().toString(), backend, slots, indices, uniforms,
                                          pipeline.getColorTargetStates(), pipeline.getDepthStencilState() != null, pipeline.pushConstantSize(), subpass);
        SceneResources.compiled(compiled, pipeline.getDepthStencilState());
        return compiled;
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

    private void destroyNative() {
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
