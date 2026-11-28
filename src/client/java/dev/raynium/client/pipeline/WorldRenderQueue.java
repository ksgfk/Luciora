package dev.raynium.client.pipeline;

import com.mojang.renderpearl.api.commands.RenderPass;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import java.util.List;
import net.minecraft.client.renderer.oit.OitStage;

/** Queue numbers used by filtering settings for Minecraft's world callbacks. */
public enum WorldRenderQueue {
    SKY(100), SOLID_TERRAIN(200), SOLID_FEATURES(210),
    TRANSLUCENT_BEFORE_TERRAIN(300, 10), TRANSLUCENT_TERRAIN(310, 0), TRANSLUCENT_AFTER_TERRAIN(320),
    CLOUDS(330, 40), WEATHER(340, 30), WORLD_BORDER(350, 20), WATER_MASK(390),
    OUTLINE(700), SEE_THROUGH(710), ALWAYS_ON_TOP(720);

    private final WorldDrawMetadata ordinary;
    private final WorldDrawMetadata[] oit;

    WorldRenderQueue(int queue) { this(queue, -1); }
    WorldRenderQueue(int queue, int stageOffset) {
        ordinary = new WorldDrawMetadata(queue, -1, List.of());
        oit = stageOffset < 0 ? null : new WorldDrawMetadata[3];
        if (oit != null) for (var stage : OitStage.values())
            oit[stage.ordinal()] = new WorldDrawMetadata(400 + 100 * stage.ordinal() + stageOffset, -1, List.of());
    }

    public int queue() { return ordinary.queue(); }
    public int queue(OitStage stage) { return metadata(stage).queue(); }
    public void mark(RenderPass pass) { RayniumGpuDevice.markWorldQueue(pass, ordinary); }
    public void mark(RenderPass pass, OitStage stage) { RayniumGpuDevice.markWorldQueue(pass, metadata(stage)); }
    private WorldDrawMetadata metadata(OitStage stage) {
        if (stage == null) return ordinary;
        if (oit == null) throw new IllegalArgumentException(name() + " has no OIT stage");
        return oit[stage.ordinal()];
    }
}
