package dev.luciora.harness;

import java.util.Collections;
import java.util.IdentityHashMap;
import java.util.Map;
import java.util.Set;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import net.minecraft.client.renderer.RenderPassLayouts;

/** Independent count of vanilla frontend calls, including repeats that extraction must discard. */
public final class DrawAudit {
    private static final Set<CompiledRenderPipeline> MANAGED = Collections.newSetFromMap(new IdentityHashMap<>());
    private static final Set<CompiledRenderPipeline> TERRAIN = Collections.newSetFromMap(new IdentityHashMap<>());
    private static GpuBufferSlice projection;
    private static boolean hand;
    static long semanticQuads;
    static int semanticCalls;
    static int raw;
    static int viewModel;
    static int matches;
    static int depthBounds;
    static int later;
    static int inputPasses;

    private DrawAudit() {
    }

    static void begin() {
        projection = RenderSystem.getProjectionMatrixBuffer();
        hand = false;
        semanticQuads = 0;
        semanticCalls = 0;
        raw = 0;
        viewModel = 0;
        matches = 0;
        depthBounds = 0;
        later = 0;
        inputPasses = 0;
    }

    public static void hand() {
        hand = true;
    }

    static void end() {
        projection = null;
    }

    /** Identify the vanilla fixture by its actual shader family, independently of the extractor's factory tags. */
    public static void compiled(RenderPipeline pipeline, CompiledRenderPipeline compiled) {
        // Optimization can remove a declared sampler buffer when the selected variant never reads it.
        if (pipeline.getShaders().values().stream().anyMatch(id -> "sodium".equals(id.getNamespace())
                && "blocks/block_layer_opaque".equals(id.getPath()))) {
            TERRAIN.add(compiled);
        }
        String path = pipeline.getLocation().getPath();
        if (!path.endsWith("breeze_wind") && !path.endsWith("energy_swirl") && !path.endsWith("particles_weather")
                && pipeline.getShaders().values().stream().anyMatch(id -> switch (id.getPath()) {
                    case "core/entity", "core/block", "core/item", "core/particle", "core/rendertype_entity_shadow" -> true;
                    default -> false;
                })) {
            MANAGED.add(compiled);
        }
    }

    public static void closed() {
        MANAGED.clear();
        TERRAIN.clear();
    }

    private static boolean terrain(FrontendRenderPipeline pipeline) {
        return TERRAIN.contains(pipeline) || pipeline.uniformIndices().containsKey("TerrainVertexBuffer")
                || pipeline.uniformIndices().containsKey("u_SectionTimeInfo");
    }

    public static void indexed(FrontendRenderPipeline pipeline, Map<String, Object> uniforms, int count, int instances) {
        var pass = pipeline.subpass();
        if (projection != null && pass != RenderPassLayouts.OIT_ACCUMULATE_SUBPASS && pass != RenderPassLayouts.OIT_TRANSMITTANCE_SUBPASS
                && !terrain(pipeline) && MANAGED.contains(pipeline)
                && (hand || projection.equals(uniforms.get("Projection")))) {
            if (count % 6 != 0 || instances != 1) {
                throw new IllegalStateException("Unexpected semantic topology " + count + " x " + instances);
            }
            semanticQuads += count / 6;
            semanticCalls++;
        }
        draw(pipeline, uniforms);
    }

    public static void draw(FrontendRenderPipeline pipeline, Map<String, Object> uniforms) {
        if (projection == null || terrain(pipeline) && !Boolean.getBoolean("luciora.harness.sodium")) {
            return;
        }
        raw++;
        var pass = pipeline.subpass();
        if (pass == RenderPassLayouts.OIT_ACCUMULATE_SUBPASS || pass == RenderPassLayouts.OIT_TRANSMITTANCE_SUBPASS) {
            // External OIT passes that consume actual subpass inputs must be retained and audited.
            boolean externalInput = SceneProbe.SODIUM && terrain(pipeline) && pipeline.uniforms().stream()
                    .anyMatch(u -> u.inputAttachmentIndex() >= 0 && uniforms.get(u.name()) instanceof GpuTextureView);
            if (!externalInput) {
                later++;
                return;
            }
            inputPasses++;
        }
        if (pass == RenderPassLayouts.OIT_DEPTH_BOUNDS_SUBPASS) {
            depthBounds++;
        }
        if (hand) {
            viewModel++;
        }
        for (var uniform : pipeline.uniforms()) {
            if (projection.equals(uniforms.get(uniform.name()))) {
                matches++;
            }
        }
    }
}
