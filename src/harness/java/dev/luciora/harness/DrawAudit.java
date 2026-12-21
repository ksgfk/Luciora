package dev.luciora.harness;

import java.util.Map;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import net.minecraft.client.renderer.RenderPassLayouts;

/** Independent count of vanilla frontend calls, including repeats that extraction must discard. */
public final class DrawAudit {
    private static GpuBufferSlice projection;
    private static boolean hand;
    static int raw;
    static int viewModel;
    static int matches;
    static int depthBounds;
    static int later;

    private DrawAudit() {
    }

    static void begin() {
        projection = RenderSystem.getProjectionMatrixBuffer();
        hand = false;
        raw = 0;
        viewModel = 0;
        matches = 0;
        depthBounds = 0;
        later = 0;
    }

    public static void hand() {
        hand = true;
    }

    static void end() {
        projection = null;
    }

    public static void draw(FrontendRenderPipeline pipeline, Map<String, Object> uniforms) {
        if (projection == null || pipeline.uniformIndices().containsKey("TerrainVertexBuffer")) {
            return;
        }
        raw++;
        var pass = pipeline.subpass();
        if (pass == RenderPassLayouts.OIT_ACCUMULATE_SUBPASS || pass == RenderPassLayouts.OIT_TRANSMITTANCE_SUBPASS) {
            later++;
            return;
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
