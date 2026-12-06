package dev.luciora.client.renderpearl;

import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.RenderPipeline;
import com.mojang.renderpearl.backend.api.BackendRenderPipeline;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import dev.luciora.bridge.NativeRenderer;
import it.unimi.dsi.fastutil.objects.Object2IntOpenHashMap;
import java.util.Arrays;
import java.util.List;
import java.util.function.BiConsumer;
import net.minecraft.client.renderer.RenderPipelines;
final class LucioraPipeline implements BackendRenderPipeline {
    final NativeRenderer owner;
    final long handle;
    final long instancedHandle;
    final String instancedMode;
    final List<LucioraPrograms.Route> instancedRoutes;
    final int[] instancedUniformMap;
    final int pushBytes;
    final ShaderOrigins.Kind origin;
    final List<LucioraPrograms.Route> routes;
    final int[] uniformMap;
    final int uniformCount;
    final LucioraPipeline urpSource;
    final int worldHelper;
    final PrimitiveTopology topology;
    final boolean logicalTerrainIds;
    private final Runnable onClose;
    private int recording;
    long lastRetainedTapeId;
    private boolean closed;

    private LucioraPipeline(NativeRenderer owner, LucioraPrograms.Preparation prepared, RenderPipeline pipeline,
                            Object2IntOpenHashMap<String> baseIndices, Runnable onClose, boolean linkedVariant) {
        this.owner = owner;
        this.topology = pipeline.getPrimitiveTopology();
        this.pushBytes = pipeline.pushConstantSize();
        this.origin = prepared.origin();
        this.routes = prepared.routes();
        worldHelper = getWorldHelper(pipeline);
        this.uniformCount = baseIndices.size();
        this.uniformMap = linkedVariant ? prepared.uniforms().stream().mapToInt(baseIndices::getInt).toArray() : null;
        this.onClose = onClose;
        urpSource = prepared.urpSource() == null ? null : new LucioraPipeline(owner, prepared.urpSource(), pipeline, baseIndices, null, true);
        long primary = 0;
        long resident = 0;
        try {
            var material = prepared.pack();
            var pass = prepared.material();
            primary = owner.registerMaterialPipeline(material, pass.shader(), pass.mode(), prepared.name(), pass.mask(), prepared.words(),
                                                     urpSource == null ? 0 : urpSource.handle);

            var inst = prepared.instanced();
            logicalTerrainIds = inst != null && inst.logicalDrawIds();
            int[] map = inst == null ? new int[0] : inst.uniforms().stream().mapToInt(baseIndices::getInt).toArray();
            if (inst != null && Arrays.stream(map).allMatch(index -> index >= 0)) {
                resident = owner.registerMaterialPipeline(material, inst.pass().shader(), inst.pass().mode(), inst.name(),
                                                          inst.pass().mask(), inst.words(), urpSource == null ? 0 : urpSource.instancedHandle);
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
            if (urpSource != null)
                urpSource.close();
            throw failure;
        }
    }

    private static int getWorldHelper(RenderPipeline pipeline) {
        if (pipeline == RenderPipelines.BLIT_DEPTH)
            return 0;
        if (pipeline == RenderPipelines.BLIT_DEPTH_DURING_DEPTH_BOUNDS)
            return 1;
        if (pipeline == RenderPipelines.BLIT_DEPTH_BOUNDS)
            return 2;
        if (pipeline == RenderPipelines.OIT_DEPTH_BOUNDS_CULL)
            return 3;
        if (pipeline == RenderPipelines.OIT_COMPOSITE)
            return 4;
        if (pipeline == RenderPipelines.INTEGRATE_DEPTH)
            return 5;
        return -1;
    }

    static FrontendRenderPipeline register(NativeRenderer owner, RenderPipeline pipeline, LucioraPrograms.Preparation prepared,
                                           BiConsumer<RenderPipeline, LucioraPipeline> onRegister,
                                           BiConsumer<RenderPipeline, LucioraPipeline> onRelease) {
        var indices = new Object2IntOpenHashMap<String>(prepared.uniforms().size());
        indices.defaultReturnValue(-1);
        for (var name : prepared.uniforms())
            indices.put(name, indices.size());
        var stage = prepared.urpSource();
        if (stage != null) {
            for (var name : stage.uniforms())
                indices.putIfAbsent(name, indices.size());
            if (stage.instanced() != null)
                for (var name : stage.instanced().uniforms())
                    indices.putIfAbsent(name, indices.size());
        }
        var ref = new LucioraPipeline[1];
        var backend = new LucioraPipeline(owner, prepared, pipeline, indices, () -> { if(onRelease!=null) onRelease.accept(pipeline,ref[0]); }, false);
        ref[0] = backend;
        if (onRegister != null)
            onRegister.accept(pipeline, backend);
        return new FrontendRenderPipeline(pipeline.getLocation().toString(), backend,
                                          pipeline.getVertexFormatBindings(), indices, BindGroupLayout.flattenUniforms(pipeline.getBindGroupLayouts()),
                                          pipeline.getColorTargetStates(), pipeline.getDepthStencilState() != null, pipeline.pushConstantSize());
    }

    boolean supportsInstanced(String mode) {
        var source = !owner.usesVanillaWorld() && urpSource != null ? urpSource : this;
        return !closed && source.instancedHandle != 0 && mode.equals(source.instancedMode);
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
        if (urpSource != null)
            urpSource.close();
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
            onClose.run();
        if (recording == 0)
            destroyNative();
    }
}
