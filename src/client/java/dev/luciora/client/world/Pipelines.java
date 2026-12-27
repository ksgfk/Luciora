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
import dev.luciora.client.terrain.TerrainGate;

import java.util.ArrayList;
import java.util.Collections;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Set;
import java.util.WeakHashMap;

import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.pipeline.variant.EntityRenderPipelineVariant;
import net.minecraft.client.renderer.pipeline.variant.TerrainRenderPipelineVariant;

public final class Pipelines {
    private static final Map<ShaderSource, ShaderOrigins> SOURCES = new IdentityHashMap<>();
    private static final Map<RenderPipeline, Candidate> FACTORIES = new IdentityHashMap<>();
    private static final Set<RenderPipeline> REGISTERED = Collections.newSetFromMap(new WeakHashMap<>());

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

    public static synchronized boolean trusted(RenderPipeline pipeline, ShaderSource source) {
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
            TerrainGate.veto(pipeline.getLocation() + " " + reason);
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

    public static synchronized void sources(ShaderSource config, ShaderOrigins origins) {
        if (origins == null) {
            SOURCES.remove(config);
            if (activeSource == config) {
                activeSource = null;
            }
        } else {
            RIGID.clear();
            latest = origins;
            activeSource = config;
            terrainVertex = origins.terrainEvidence("minecraft:shaders/core/terrain.vsh", true) == null;
            terrainShader = terrainVertex && origins.terrainEvidence("minecraft:shaders/core/terrain.fsh", false) == null;
            SOURCES.put(config, origins);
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
