package dev.luciora.client.world;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.blaze3d.vertex.DefaultVertexFormat;
import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.BlendFunction;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.pipeline.DepthStencilState;
import com.mojang.renderpearl.api.pipeline.PolygonMode;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import dev.luciora.bridge.DrawWriter;
import dev.luciora.client.renderpearl.CanvasPolicy;
import dev.luciora.client.terrain.TerrainGate;

import java.lang.ref.WeakReference;
import java.util.ArrayList;
import java.util.Collections;
import java.util.IdentityHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Set;
import java.util.WeakHashMap;
import java.util.concurrent.CompletableFuture;
import java.util.function.Consumer;

import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.pipeline.variant.EntityRenderPipelineVariant;
import net.minecraft.client.renderer.pipeline.variant.TerrainRenderPipelineVariant;
import net.minecraft.server.packs.resources.PreparableReloadListener;

public final class Pipelines {
    private static final int MAX_ABANDONED_SOURCES = 64;
    private static final String CRUMBLING_VERTEX = "minecraft:shaders/core/rendertype_crumbling.vsh";
    private static final String CRUMBLING_FRAGMENT = "minecraft:shaders/core/rendertype_crumbling.fsh";
    private static final Map<ShaderSource, ShaderOrigins> SOURCES = new IdentityHashMap<>();
    private static final Map<ShaderSource, ReloadAttempt> PENDING_ATTEMPTS = new IdentityHashMap<>();
    private static final List<WeakReference<ShaderSource>> ABANDONED_SOURCES = new ArrayList<>(4);
    private static final Map<PreparableReloadListener.SharedState, CompletableFuture<Void>> RELOAD_SIGNALS = new WeakHashMap<>();
    private static final Map<RenderPipeline, Candidate> FACTORIES = new IdentityHashMap<>();
    private static final Set<RenderPipeline> REGISTERED = Collections.newSetFromMap(new WeakHashMap<>());

    public static final class ReloadAttempt {
        private static final int PENDING = 0;
        private static final int APPLIED = 1;
        private static final int ABANDONED = 2;

        private final Consumer<ShaderSource> onAbandon;
        // Guarded by Pipelines.class so state transitions and PENDING_ATTEMPTS updates are atomic;
        // onAbandon is always invoked outside the monitor.
        private int state = PENDING;
        private ShaderSource source;
        private boolean abandonNotified;
        private Set<String> deferredTerrainVetoes;

        ReloadAttempt(Consumer<ShaderSource> onAbandon) {
            this.onAbandon = Objects.requireNonNull(onAbandon, "onAbandon");
        }

        public void bindSource(ShaderSource configs) {
            if (configs == null) {
                return;
            }
            boolean shouldAbandon = false;
            synchronized (Pipelines.class) {
                if (state == PENDING) {
                    if (source != null && source != configs) {
                        unregisterPendingAttemptLocked(source, this);
                        deferredTerrainVetoes = null;
                    }
                    source = configs;
                    PENDING_ATTEMPTS.put(configs, this);
                } else if (state == ABANDONED) {
                    unregisterPendingAttemptLocked(configs, this);
                    deferredTerrainVetoes = null;
                    if (activeSource != configs) {
                        markAbandonedSource(configs);
                    }
                    if (!abandonNotified) {
                        abandonNotified = true;
                        shouldAbandon = true;
                    }
                } else {
                    unregisterPendingAttemptLocked(configs, this);
                }
            }
            if (shouldAbandon) {
                onAbandon.accept(configs);
            }
        }

        public void watchListenerFuture(CompletableFuture<?> future) {
            if (future == null) {
                return;
            }
            future.whenComplete((ignored, error) -> {
                if (error != null) {
                    fail();
                }
            });
        }

        void deferTerrainVetoLocked(String reason) {
            if (state == PENDING && reason != null) {
                if (deferredTerrainVetoes == null) {
                    deferredTerrainVetoes = new LinkedHashSet<>();
                }
                deferredTerrainVetoes.add(reason);
            }
        }

        void clearDeferredTerrainVetoesLocked() {
            deferredTerrainVetoes = null;
        }

        List<String> markAppliedAndTakeVetoesLocked() {
            if (state == PENDING) {
                state = APPLIED;
                if (source != null) {
                    unregisterPendingAttemptLocked(source, this);
                    source = null;
                }
                List<String> vetoes = deferredTerrainVetoes == null ? null : new ArrayList<>(deferredTerrainVetoes);
                deferredTerrainVetoes = null;
                return vetoes;
            }
            return null;
        }

        public void fail() {
            ShaderSource abandoned = null;
            synchronized (Pipelines.class) {
                if (state == PENDING) {
                    state = ABANDONED;
                    ShaderSource bound = source;
                    source = null;
                    deferredTerrainVetoes = null;
                    if (bound != null) {
                        unregisterPendingAttemptLocked(bound, this);
                        if (activeSource != bound) {
                            markAbandonedSource(bound);
                        }
                        if (!abandonNotified) {
                            abandonNotified = true;
                            abandoned = bound;
                        }
                    }
                }
            }
            if (abandoned != null) {
                onAbandon.accept(abandoned);
            }
        }
    }

    public static synchronized CompletableFuture<Void> beginReload(PreparableReloadListener.SharedState sharedState) {
        var signal = new CompletableFuture<Void>();
        if (sharedState != null) {
            RELOAD_SIGNALS.put(sharedState, signal);
        }
        return signal;
    }

    public static synchronized void endReload(PreparableReloadListener.SharedState sharedState) {
        if (sharedState != null) {
            RELOAD_SIGNALS.remove(sharedState);
        }
    }

    public static ReloadAttempt startShaderReload(PreparableReloadListener.SharedState sharedState, Consumer<ShaderSource> onAbandon) {
        var attempt = new ReloadAttempt(onAbandon);
        CompletableFuture<Void> signal;
        synchronized (Pipelines.class) {
            signal = sharedState == null ? null : RELOAD_SIGNALS.get(sharedState);
        }
        if (signal != null) {
            signal.whenComplete((ignored, error) -> {
                if (error != null) {
                    attempt.fail();
                }
            });
        }
        return attempt;
    }

    private static void unregisterPendingAttemptLocked(ShaderSource configs, ReloadAttempt attempt) {
        if (PENDING_ATTEMPTS.get(configs) == attempt) {
            PENDING_ATTEMPTS.remove(configs);
        }
    }

    private static boolean isAbandonedSource(ShaderSource source) {
        if (source == null) {
            return false;
        }
        ABANDONED_SOURCES.removeIf(ref -> ref.get() == null);
        for (int i = ABANDONED_SOURCES.size() - 1; i >= 0; --i) {
            if (ABANDONED_SOURCES.get(i).get() == source) {
                return true;
            }
        }
        return false;
    }

    private static void markAbandonedSource(ShaderSource source) {
        if (source == null || isAbandonedSource(source)) {
            return;
        }
        if (ABANDONED_SOURCES.size() >= MAX_ABANDONED_SOURCES) {
            ABANDONED_SOURCES.removeFirst();
        }
        ABANDONED_SOURCES.add(new WeakReference<>(source));
    }

    public static synchronized void register(RenderPipeline pipeline) {
        if (pipeline != null) {
            REGISTERED.add(pipeline);
        }
    }

    public static synchronized List<RenderPipeline> registeredSnapshot() {
        return new ArrayList<>(REGISTERED);
    }

    public static synchronized ShaderSource activeSource() {
        return activeSource;
    }

    public interface Tracked {
        Info luciora$info();

        void luciora$info(Info info);
    }

    private static final Map<RenderPipeline, String> TERRAIN = new IdentityHashMap<>();
    private static final Map<RenderPipeline, String> CRUMBLING = new IdentityHashMap<>();
    private static final Map<RenderPipeline, String> SIGNATURES = new IdentityHashMap<>();
    private static final Map<RenderPipeline, Boolean> RIGID = new IdentityHashMap<>();
    private static volatile boolean extendedTerrainColors;
    private static long sequence;

    static synchronized boolean rigid(RenderPipeline pipeline) {
        return RIGID.containsKey(pipeline);
    }

    public static boolean extendedTerrainColors() {
        return extendedTerrainColors;
    }

    public static synchronized void terrain(RenderPipeline pipeline, TerrainRenderPipelineVariant variant) {
        if (variant == TerrainRenderPipelineVariant.SOLID || variant == TerrainRenderPipelineVariant.CUTOUT || variant == TerrainRenderPipelineVariant.TRANSLUCENT) {
            TERRAIN.computeIfAbsent(pipeline, Pipelines::signature);
            if (pipeline.getShaderDefines().flags().contains("C_EXTENDED_TERRAIN_VERTEX_COLORS") || pipeline.getShaderDefines().values().containsKey("C_EXTENDED_TERRAIN_VERTEX_COLORS")) {
                extendedTerrainColors = true;
            }
        }
    }

    private static String signature(RenderPipeline pipeline) {
        var result = new StringBuilder().append(pipeline.getShaders()).append(pipeline.getPolygonMode()).append(pipeline.getPrimitiveTopology()).append(pipeline.getDepthStencilState()).append(pipeline.getColorTargetStates()).append(pipeline.isCull()).append(pipeline.getShaderDefines()).append(BindGroupLayout.flattenUniforms(pipeline.getBindGroupLayouts()));
        for (var format : pipeline.getVertexFormatBindings()) {
            result.append('/');
            if (format != null) {
                result.append(format.getVertexSize()).append('/').append(format.getStepRate());
                for (var element : format.getElements()) {
                    result.append(element.name()).append(element.format()).append('@').append(element.offset());
                }
            }
        }
        return result.toString();
    }

    private static String rejectedSource(RenderPipeline pipeline, ShaderSource source, boolean allowEquivalent) {
        var origins = SOURCES.get(source);
        if (origins == null || !pipeline.getShaders().containsKey(ShaderType.FRAGMENT) || !pipeline.getShaders().containsKey(ShaderType.VERTEX)) {
            return "missing shader source or stage";
        }
        for (var entry : pipeline.getShaders().entrySet()) {
            var id = entry.getValue();
            var failure = origins.terrainEvidence(id.getNamespace() + ":shaders/" + id.getPath() + entry.getKey().getExtension(), allowEquivalent && entry.getKey() == ShaderType.VERTEX);
            if (failure != null) {
                return failure;
            }
        }
        return null;
    }

    public static synchronized boolean supportsZeroBaseTerrain(RenderPipeline pipeline, ShaderSource source) {
        // This proves the packed vertex addressing contract only. The batch still has to prove each baseVertex.
        return TERRAIN.containsKey(pipeline) && !pipeline.getVertexFormatBindings().isEmpty() && pipeline.getVertexFormatBinding(0) == DefaultVertexFormat.CHUNK_DATA_INSTANCED && rejectedSource(pipeline, source, true) == null;
    }

    public static synchronized void crumbling(RenderPipeline pipeline, boolean nonOit) {
        if (pipeline == null) {
            return;
        }
        factory(pipeline, false, true, false, false);
        if (nonOit && CanvasPolicy.isCrumblingOverlayState(pipeline)) {
            CRUMBLING.computeIfAbsent(pipeline, Pipelines::signature);
        }
    }

    /**
     * Positive provenance proof for vanilla block-breaking crumbling overlay pipelines.
     * Requires canonical RenderPipelines.crumbling(null) factory registration, unmodified signature,
     * exact overlay raster state, and vanilla shader/include origins on the evaluated ShaderSource.
     */
    public static synchronized boolean crumblingOverlay(RenderPipeline pipeline, ShaderSource source) {
        if (pipeline == null || source == null || isAbandonedSource(source) || !CanvasPolicy.isCrumblingOverlayState(pipeline)) {
            return false;
        }
        String expected = CRUMBLING.get(pipeline);
        if (expected == null || !expected.equals(signature(pipeline))) {
            return false;
        }
        ShaderOrigins origins = SOURCES.get(source);
        return origins != null && origins.vanilla(CRUMBLING_VERTEX) && origins.vanilla(CRUMBLING_FRAGMENT);
    }

    public static synchronized boolean trusted(RenderPipeline pipeline, ShaderSource source) {
        if (isAbandonedSource(source)) {
            return false;
        }
        String expected = TERRAIN.get(pipeline);
        boolean consumer = expected != null || pipeline.getVertexFormatBindings().stream().anyMatch(format -> format == DefaultVertexFormat.BLOCK || format == DefaultVertexFormat.CHUNK_DATA_INSTANCED) || BindGroupLayout.flattenUniforms(pipeline.getBindGroupLayouts()).stream().anyMatch(u -> u.name().equals("TerrainVertexBuffer") || u.name().equals("ChunkSection"));
        if (expected == null) {
            expected = SIGNATURES.get(pipeline);
        }
        boolean equivalent = TERRAIN.containsKey(pipeline);
        String reason = rejectedSource(pipeline, source, equivalent);
        if (reason == null && (expected == null || !expected.equals(signature(pipeline)))) {
            reason = "unknown factory, layout or raster state";
        }
        if (reason != null && consumer) {
            String vetoReason = pipeline.getLocation() + " " + reason;
            ReloadAttempt pending = source == null || source == activeSource ? null : PENDING_ATTEMPTS.get(source);
            if (pending != null) {
                pending.deferTerrainVetoLocked(vetoReason);
            } else {
                TerrainGate.veto(vetoReason);
            }
        }
        return reason == null;
    }

    private Pipelines() {
    }

    private record Candidate(boolean managed, boolean translucent, boolean eyes, boolean overlay, boolean lightmap) {
    }

    public record Info(DrawWriter.Raster raster, boolean standard, DrawWriter.Material material, boolean overlay,
                       boolean lightmap) {
    }

    private static ShaderOrigins latest;
    private static ShaderSource activeSource;

    // The feature dispatcher decides whether there is a water mask after section extraction.
    // Prove both possible classic pipelines before omitting any section.
    public static synchronized boolean orderedTerrain(boolean multiDraw, boolean improvedFog, boolean wireframe) {
        return activeSource != null
            && orderedVariant(multiDraw, improvedFog, wireframe, false)
            && orderedVariant(multiDraw, improvedFog, wireframe, true);
    }

    private static boolean orderedVariant(boolean multiDraw, boolean fog, boolean wireframe, boolean water) {
        var pipeline = ChunkSectionLayer.TRANSLUCENT.pipeline(multiDraw, fog, false, wireframe, null, water);
        var colors = pipeline.getColorTargetStates();
        var defines = pipeline.getShaderDefines();
        var expectedPoly = wireframe ? PolygonMode.WIREFRAME : PolygonMode.FILL;
        boolean blendOk = wireframe ? colors.getFirst().blendFunction().isEmpty() : BlendFunction.TRANSLUCENT.equals(colors.getFirst().blendFunction().orElse(null));
        boolean vertexOk = multiDraw
            ? !pipeline.getVertexFormatBindings().isEmpty() && pipeline.getVertexFormatBinding(0) == DefaultVertexFormat.CHUNK_DATA_INSTANCED
            : pipeline.getVertexFormatBindings().stream().allMatch(Objects::isNull)
                && BindGroupLayout.flattenUniforms(pipeline.getBindGroupLayouts()).stream().anyMatch(u -> u.name().equals("ChunkSection"));
        return TERRAIN.containsKey(pipeline) && pipeline.isCull() && pipeline.getPolygonMode() == expectedPoly && DepthStencilState.DEFAULT.equals(pipeline.getDepthStencilState()) && "0.1".equals(defines.values().get("ALPHA_CUTOUT")) && defines.flags().contains("CHECK_WATER_MASK") == water && defines.flags().contains("IMPROVED_FOG") == fog && !defines.flags().contains("CLOUDS_IN_FOG") && colors.size() == 1 && colors.getFirst() != null && (colors.getFirst().writeMask() & 15) == 15 && blendOk && vertexOk && trusted(pipeline, activeSource);
    }

    private static volatile boolean terrainVertex;
    private static volatile boolean terrainShader;

    public static boolean terrainVertex() {
        return terrainVertex;
    }

    public static boolean terrainShader() {
        return terrainShader;
    }

    public static synchronized boolean cleanTerrain() {
        if (latest == null) {
            return false;
        }
        for (String stage : new String[]{"terrain.vsh", "terrain.fsh"}) {
            String failure = latest.terrainEvidence("minecraft:shaders/core/" + stage, true);
            if (failure != null) {
                TerrainGate.veto(failure);
                return false;
            }
        }
        return true;
    }

    public static synchronized void registerSource(ShaderSource config, ShaderOrigins origins) {
        if (config == null) {
            return;
        }
        if (origins == null) {
            removeSource(config);
            return;
        }
        SOURCES.put(config, origins);
    }

    public static synchronized void activateSource(ShaderSource config) {
        if (config == null) {
            return;
        }
        ReloadAttempt attempt = PENDING_ATTEMPTS.remove(config);
        List<String> deferredVetoes = attempt == null ? null : attempt.markAppliedAndTakeVetoesLocked();
        ShaderOrigins origins = SOURCES.get(config);
        if (origins == null) {
            return;
        }
        if (deferredVetoes != null) {
            for (String reason : deferredVetoes) {
                TerrainGate.veto(reason);
            }
        }
        RIGID.clear();
        latest = origins;
        activeSource = config;
        terrainVertex = origins.terrainEvidence("minecraft:shaders/core/terrain.vsh", true) == null;
        terrainShader = terrainVertex && origins.terrainEvidence("minecraft:shaders/core/terrain.fsh", false) == null;
    }

    public static synchronized void abandonSource(ShaderSource config) {
        if (config == null) {
            return;
        }
        ReloadAttempt pending = PENDING_ATTEMPTS.remove(config);
        if (pending != null) {
            pending.clearDeferredTerrainVetoesLocked();
        }
        if (activeSource == config) {
            return;
        }
        SOURCES.remove(config);
        markAbandonedSource(config);
    }

    public static synchronized void removeSource(ShaderSource config) {
        if (config == null) {
            return;
        }
        ReloadAttempt pending = PENDING_ATTEMPTS.remove(config);
        if (pending != null) {
            pending.clearDeferredTerrainVetoesLocked();
        }
        SOURCES.remove(config);
        if (activeSource == config) {
            activeSource = null;
            latest = null;
            terrainVertex = false;
            terrainShader = false;
            RIGID.clear();
        } else if (pending != null) {
            markAbandonedSource(config);
        }
    }

    public static synchronized void factory(RenderPipeline pipeline, boolean managed, boolean translucent, boolean overlay, boolean lightmap) {
        if (!FACTORIES.containsKey(pipeline)) {
            SIGNATURES.put(pipeline, signature(pipeline));
            FACTORIES.put(pipeline, new Candidate(managed, translucent, false, overlay, lightmap));
        }
    }

    public static synchronized void entity(RenderPipeline pipeline, EntityRenderPipelineVariant variant) {
        if (FACTORIES.containsKey(pipeline)) {
            return;
        }
        SIGNATURES.put(pipeline, signature(pipeline));
        boolean lit = variant != EntityRenderPipelineVariant.BREEZE_WIND && variant != EntityRenderPipelineVariant.ENERGY_SWIRL;
        FACTORIES.put(pipeline, new Candidate(lit, variant.supportsOit(), variant == EntityRenderPipelineVariant.EYES, variant.hasOverlay(), !variant.isEmissive()));
    }

    private static DrawWriter.Material material(RenderPipeline pipeline, Candidate candidate) {
        var format = pipeline.getVertexFormatBinding(0);
        int layout;
        if (format == DefaultVertexFormat.ENTITY) {
            layout = 0;
        } else if (format == DefaultVertexFormat.BLOCK) {
            layout = 2;
        } else if (format == DefaultVertexFormat.PARTICLE) {
            layout = 3;
        } else if (format == DefaultVertexFormat.POSITION_COLOR_TEX_LIGHTMAP) {
            layout = 4;
        } else if (format == DefaultVertexFormat.ENTITY_GLINT_SPECIAL) {
            layout = 5;
        } else {
            return null;
        }
        var defines = pipeline.getShaderDefines();
        float cutoff = Float.parseFloat(defines.values().getOrDefault("ALPHA_CUTOUT", "0"));
        int flags = (pipeline.isCull() ? 1 : 0) | (defines.flags().contains("GLINT") ? DrawPolicy.GLINT : 0) | (defines.flags().contains("DISSOLVE") ? DrawPolicy.DISSOLVE : 0) | (candidate.eyes ? 8 : 0);
        int alpha = candidate.translucent ? 2 : cutoff > 0 ? 1 : 0;
        return new DrawWriter.Material(layout, alpha, cutoff, flags, format.getVertexSize());
    }

    private static int blend(FrontendRenderPipeline pipeline) {
        for (var target : pipeline.colorTargetStates()) {
            if (target == null || target.blendFunction().isEmpty()) {
                continue;
            }
            var function = target.blendFunction().get();
            if (function.equals(BlendFunction.TRANSLUCENT) || function.equals(BlendFunction.TRANSLUCENT_PREMULTIPLIED_ALPHA)) {
                return 1;
            }
            return function.equals(BlendFunction.ADDITIVE) || function.equals(BlendFunction.LIGHTNING) ? 2 : 3;
        }
        return 0;
    }

    public static synchronized void compiled(FrontendRenderPipeline pipeline, DepthStencilState depth) {
        DrawWriter.Raster raster = new DrawWriter.Raster(++sequence, depth != null, depth != null && depth.writeDepth(), depth == null ? 0 : depth.depthTest().ordinal(), depth != null && (depth.depthBiasScaleFactor() != 0 || depth.depthBiasConstant() != 0), blend(pipeline));
        ((Tracked) (Object) pipeline).luciora$info(new Info(raster, false, null, false, false));
    }

    public static synchronized void resolve(CompiledRenderPipeline compiled, RenderPipeline pipeline, ShaderSource source) {
        if (!(compiled instanceof Tracked tracked)) {
            return;
        }
        Info info = tracked.luciora$info();
        Candidate candidate = FACTORIES.get(pipeline);
        if (info == null || info.standard || candidate == null || !trusted(pipeline, source)) {
            return;
        }
        if (candidate.managed && !candidate.translucent && pipeline.getVertexFormatBinding(0) == DefaultVertexFormat.ENTITY) {
            RIGID.put(pipeline, true);
        }
        tracked.luciora$info(new Info(info.raster, true, candidate.managed ? material(pipeline, candidate) : null, candidate.overlay, candidate.lightmap));
    }

    static Info get(FrontendRenderPipeline pipeline) {
        return ((Tracked) (Object) pipeline).luciora$info();
    }
}
