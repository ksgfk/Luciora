package dev.luciora.client.world;

import java.util.IdentityHashMap;
import java.util.Map;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.blaze3d.vertex.DefaultVertexFormat;
import com.mojang.renderpearl.api.pipeline.BlendFunction;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.pipeline.DepthStencilState;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import dev.luciora.bridge.DrawWriter;
import net.minecraft.client.renderer.pipeline.variant.EntityRenderPipelineVariant;

public final class Pipelines {
    private static final Map<ShaderSource, ShaderOrigins> SOURCES = new IdentityHashMap<>();
    private static final Map<RenderPipeline, Candidate> FACTORIES = new IdentityHashMap<>();
    public interface Tracked {
        Info luciora$info();
        void luciora$info(Info info);
    }

    private static long sequence;

    private Pipelines() {
    }

    private record Candidate(boolean managed, boolean translucent, boolean eyes, boolean overlay, boolean lightmap) {
    }

    public record Info(DrawWriter.Raster raster, boolean standard, DrawWriter.Material material, boolean overlay, boolean lightmap) {
    }

    public static synchronized void sources(ShaderSource config, ShaderOrigins origins) {
        if (origins == null) {
            SOURCES.remove(config);
        } else {
            SOURCES.put(config, origins);
        }
    }

    public static synchronized void factory(RenderPipeline pipeline, boolean managed, boolean translucent,
                                            boolean overlay, boolean lightmap) {
        if (!FACTORIES.containsKey(pipeline)) {
            FACTORIES.put(pipeline, new Candidate(managed, translucent, false, overlay, lightmap));
        }
    }

    public static synchronized void entity(RenderPipeline pipeline, EntityRenderPipelineVariant variant) {
        if (FACTORIES.containsKey(pipeline)) {
            return;
        }
        boolean lit = variant != EntityRenderPipelineVariant.BREEZE_WIND && variant != EntityRenderPipelineVariant.ENERGY_SWIRL
                && EntityRenderPipelineVariant.values().stream().anyMatch(value -> value == variant);
        FACTORIES.put(pipeline, new Candidate(lit, variant.supportsOit(), variant == EntityRenderPipelineVariant.EYES,
                variant.hasOverlay(), !variant.isEmissive()));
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
        int flags = (pipeline.isCull() ? 1 : 0) | (defines.flags().contains("GLINT") ? DrawPolicy.GLINT : 0)
                | (defines.flags().contains("DISSOLVE") ? DrawPolicy.DISSOLVE : 0) | (candidate.eyes ? 8 : 0);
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
        DrawWriter.Raster raster = new DrawWriter.Raster(++sequence, depth != null, depth != null && depth.writeDepth(),
                depth == null ? 0 : depth.depthTest().ordinal(),
                depth != null && (depth.depthBiasScaleFactor() != 0 || depth.depthBiasConstant() != 0), blend(pipeline));
        ((Tracked) (Object) pipeline).luciora$info(new Info(raster, false, null, false, false));
    }

    public static synchronized void resolve(CompiledRenderPipeline compiled, RenderPipeline pipeline, ShaderSource source) {
        if (!(compiled instanceof Tracked tracked)) {
            return;
        }
        Info info = tracked.luciora$info();
        Candidate candidate = FACTORIES.get(pipeline);
        ShaderOrigins origins = SOURCES.get(source);
        if (info == null || info.standard || candidate == null || origins == null) {
            return;
        }
        for (var entry : pipeline.getShaders().entrySet()) {
            var id = entry.getValue();
            if (!origins.vanilla(id.getNamespace() + ":shaders/" + id.getPath() + entry.getKey().getExtension())) {
                return;
            }
        }
        tracked.luciora$info(new Info(info.raster, true, candidate.managed ? material(pipeline, candidate) : null,
                candidate.overlay, candidate.lightmap));
    }

    static Info get(FrontendRenderPipeline pipeline) {
        return ((Tracked) (Object) pipeline).luciora$info();
    }
}
