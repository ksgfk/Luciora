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
    DEPTH_BOUNDS("depth_bounds", false),
    CULLED_BOUNDS("depth_bounds_culled", false),
    TRANSMITTANCE_0("transmittance/0", false),
    TRANSMITTANCE_1("transmittance/1", false),
    ACCUMULATION("accumulation", false),
    CLOUD_DEPTH("cloud_depth", true),
    WATER_DEPTH("terrain_water_patch_depth", true),
    GIZMO_DEPTH("always_on_top_depth", true),
    ENTITY_OUTLINE("entity_outline", false);

    public final String textureName;
    public final boolean depth;

    WorldAttachment(String path, boolean depth) {
        textureName = "raynium:" + path;
        this.depth = depth;
    }

    public static EnumMap<WorldAttachment, GpuTexture> resolve(FramePass pass, LevelTargetBundle targets, boolean oit, boolean outline) {
        return resolve(pass, capture(targets, oit, outline));
    }

    public static EnumMap<WorldAttachment, ResourceHandle<RenderTarget>> capture(LevelTargetBundle targets, boolean oit, boolean outline) {
        var result = new EnumMap<WorldAttachment, ResourceHandle<RenderTarget>>(WorldAttachment.class);
        if (oit) {
            result.put(DEPTH_BOUNDS, targets.depthBounds);
            result.put(CULLED_BOUNDS, targets.depthBoundsCulled);
            result.put(TRANSMITTANCE_0, targets.transmittance.get(0));
            result.put(TRANSMITTANCE_1, targets.transmittance.get(1));
            result.put(ACCUMULATION, targets.accumulate);
            result.put(CLOUD_DEPTH, targets.oitCloudDepth);
            result.put(WATER_DEPTH, targets.oitTerrainWithWaterPatchDepth);
        }
        result.put(GIZMO_DEPTH, targets.alwaysOnTopDepth);
        if (outline)
            result.put(ENTITY_OUTLINE, targets.entityOutline);
        return result;
    }

    public static EnumMap<WorldAttachment, GpuTexture> resolve(FramePass pass, EnumMap<WorldAttachment, ResourceHandle<RenderTarget>> attachments) {
        var result = new EnumMap<WorldAttachment, GpuTexture>(WorldAttachment.class);
        attachments.forEach((role, handle) -> role.add(result, pass, handle));
        return result;
    }

    private void add(EnumMap<WorldAttachment, GpuTexture> result, FramePass pass, ResourceHandle<RenderTarget> handle) {
        if (!(handle instanceof FrameGraphBuilder.Handle<RenderTarget> version))
            return;
        if (version.holder instanceof FrameGraphBuilder.InternalVirtualResource<RenderTarget> internal &&
            (!((FrameGraphBuilder.Pass)pass).requiredResourceIds.get(internal.id) || internal.physicalResource == null))
            return;
        var target = handle.get();
        result.put(this, depth ? target.getDepthTexture() : target.getColorTexture());
    }
}
