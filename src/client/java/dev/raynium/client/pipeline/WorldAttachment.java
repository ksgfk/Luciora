package dev.raynium.client.pipeline;

import com.mojang.blaze3d.framegraph.FrameGraphBuilder;
import com.mojang.blaze3d.framegraph.FramePass;
import com.mojang.blaze3d.pipeline.RenderTarget;
import com.mojang.blaze3d.resource.ResourceHandle;
import com.mojang.renderpearl.api.textures.GpuTexture;
import java.util.EnumMap;
import net.minecraft.client.renderer.LevelTargetBundle;

/** Named inputs and outputs published by the Minecraft world node. */
public enum WorldAttachment {
    DEPTH_BOUNDS("depth_bounds", false), CULLED_BOUNDS("depth_bounds_culled", false),
    TRANSMITTANCE_0("transmittance/0", false), TRANSMITTANCE_1("transmittance/1", false),
    ACCUMULATION("accumulation", false), CLOUD_DEPTH("cloud_depth", true), WATER_DEPTH("terrain_water_patch_depth", true),
    GIZMO_DEPTH("always_on_top_depth", true), ENTITY_OUTLINE("entity_outline", false);

    public final String textureName;
    public final boolean depth;

    WorldAttachment(String path, boolean depth) {
        textureName = "raynium:" + path;
        this.depth = depth;
    }

    public static EnumMap<WorldAttachment, GpuTexture> resolve(FramePass pass, LevelTargetBundle targets, boolean oit, boolean outline) {
        var result = new EnumMap<WorldAttachment, GpuTexture>(WorldAttachment.class);
        if (oit) {
            DEPTH_BOUNDS.add(result, pass, targets.depthBounds);
            CULLED_BOUNDS.add(result, pass, targets.depthBoundsCulled);
            TRANSMITTANCE_0.add(result, pass, targets.transmittance.get(0));
            TRANSMITTANCE_1.add(result, pass, targets.transmittance.get(1));
            ACCUMULATION.add(result, pass, targets.accumulate);
            CLOUD_DEPTH.add(result, pass, targets.oitCloudDepth);
            WATER_DEPTH.add(result, pass, targets.oitTerrainWithWaterPatchDepth);
        }
        GIZMO_DEPTH.add(result, pass, targets.alwaysOnTopDepth);
        if (outline) ENTITY_OUTLINE.add(result, pass, targets.entityOutline);
        return result;
    }

    private void add(EnumMap<WorldAttachment, GpuTexture> result, FramePass pass, ResourceHandle<RenderTarget> handle) {
        if (!(handle instanceof FrameGraphBuilder.Handle<RenderTarget> version)) return;
        if (version.holder instanceof FrameGraphBuilder.InternalVirtualResource<RenderTarget> internal &&
            (!((FrameGraphBuilder.Pass)pass).requiredResourceIds.get(internal.id) || internal.physicalResource == null)) return;
        var target = handle.get();
        result.put(this, depth ? target.getDepthTexture() : target.getColorTexture());
    }
}
