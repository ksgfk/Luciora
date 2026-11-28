package dev.raynium.client.renderpearl;

import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.RenderPipeline;
import com.mojang.renderpearl.backend.api.BackendRenderPipeline;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import dev.raynium.bridge.NativeRenderer;
import it.unimi.dsi.fastutil.objects.Object2IntOpenHashMap;
import java.util.ArrayList;
import java.util.List;
import java.util.function.BiConsumer;
final class RayniumPipeline implements BackendRenderPipeline {
    final NativeRenderer owner;
    final long handle;
    final long instancedHandle;
    final String instancedMode;
    final List<RayniumPrograms.Route> instancedRoutes;
    final int[] instancedUniformMap;
    final int pushBytes;
    final ShaderOrigins.Kind origin;
    final List<RayniumPrograms.Route> routes;
    final int[] uniformMap;
    final int uniformCount;
    final List<RayniumPipeline> worldStages;
    final boolean worldAlternative;
    private final String lightMode;
    final PrimitiveTopology topology;
    final boolean logicalTerrainIds;
    private final Runnable onClose;
    private int recording;
    long lastRetainedTapeId;
    private boolean closed;

    private RayniumPipeline(NativeRenderer owner, RayniumPrograms.Preparation prepared, RenderPipeline pipeline,
                            Object2IntOpenHashMap<String> baseIndices, Runnable onClose, boolean worldAlternative) {
        this.owner = owner;
        this.topology = pipeline.getPrimitiveTopology();
        this.pushBytes = pipeline.pushConstantSize();
        this.origin = prepared.origin();
        this.routes = prepared.routes();
        this.worldAlternative = worldAlternative;
        this.lightMode = prepared.material().mode();
        this.uniformCount = baseIndices.size();
        this.uniformMap = worldAlternative ? prepared.uniforms().stream().mapToInt(baseIndices::getInt).toArray() : null;
        this.onClose = onClose;
        var material = prepared.pack();
        this.handle = owner.registerMaterialPipeline(material, prepared.material().shader(), prepared.material().mode(), prepared.name(), prepared.material().mask(), prepared.words());
        var inst = prepared.instanced();
        logicalTerrainIds = inst != null && inst.logicalDrawIds();
        if (inst != null) {
            int[] map = new int[inst.uniforms().size()];
            boolean allMapped = true;
            for (int i = 0; i < map.length; ++i) {
                int baseIndex = baseIndices.getInt(inst.uniforms().get(i));
                if (baseIndex < 0) {
                    allMapped = false;
                    break;
                }
                map[i] = baseIndex;
            }
            if (allMapped) {
                try {
                    this.instancedHandle = owner.registerMaterialPipeline(material, inst.pass().shader(), inst.pass().mode(), inst.name(), inst.pass().mask(), inst.words());
                } catch (RuntimeException | Error failure) {
                    owner.destroyPipeline(handle);
                    throw failure;
                }
                this.instancedMode = inst.mode();
                this.instancedRoutes = inst.routes();
                this.instancedUniformMap = map;
            } else {
                this.instancedHandle = 0;
                this.instancedMode = null;
                this.instancedRoutes = List.of();
                this.instancedUniformMap = new int[0];
            }
        } else {
            this.instancedHandle = 0;
            this.instancedMode = null;
            this.instancedRoutes = List.of();
            this.instancedUniformMap = new int[0];
        }
        var stages = new ArrayList<RayniumPipeline>(prepared.worldStages().size());
        try {
            for (var stage : prepared.worldStages()) stages.add(new RayniumPipeline(owner, stage, pipeline, baseIndices, null, true));
            worldStages = List.copyOf(stages);
        } catch (RuntimeException | Error failure) {
            stages.forEach(RayniumPipeline::close);
            if (instancedHandle != 0) owner.destroyPipeline(instancedHandle);
            owner.destroyPipeline(handle);
            throw failure;
        }
    }

    static FrontendRenderPipeline register(NativeRenderer owner, RenderPipeline pipeline, RayniumPrograms.Preparation prepared,
                                           BiConsumer<RenderPipeline, RayniumPipeline> onRegister,
                                           BiConsumer<RenderPipeline, RayniumPipeline> onRelease) {
        var indices = new Object2IntOpenHashMap<String>(prepared.uniforms().size());
        indices.defaultReturnValue(-1);
        for (var name : prepared.uniforms())
            indices.put(name, indices.size());
        for (var stage : prepared.worldStages()) {
            for (var name : stage.uniforms()) indices.putIfAbsent(name, indices.size());
            if (stage.instanced() != null)
                for (var name : stage.instanced().uniforms()) indices.putIfAbsent(name, indices.size());
        }
        var ref = new RayniumPipeline[1];
        var backend = new RayniumPipeline(owner, prepared, pipeline, indices, () -> { if(onRelease!=null) onRelease.accept(pipeline,ref[0]); }, false);
        ref[0] = backend;
        if (onRegister != null)
            onRegister.accept(pipeline, backend);
        return new FrontendRenderPipeline(pipeline.getLocation().toString(), backend,
                                          pipeline.getVertexFormatBindings(), indices, BindGroupLayout.flattenUniforms(pipeline.getBindGroupLayouts()),
                                          pipeline.getColorTargetStates(), pipeline.getDepthStencilState() != null, pipeline.pushConstantSize());
    }

    boolean supportsInstanced(String mode) {
        if (closed || instancedHandle == 0 || !mode.equals(instancedMode)) return false;
        for (var stage : worldStages)
            if (stage.instancedHandle == 0 && owner.requestsWorldMode(stage.lightMode)) return false;
        return true;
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
        worldStages.forEach(RayniumPipeline::close);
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
            onClose.run();
        if (recording == 0)
            destroyNative();
    }
}
