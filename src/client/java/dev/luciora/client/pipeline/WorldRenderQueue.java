package dev.luciora.client.pipeline;

import com.mojang.renderpearl.api.commands.RenderPass;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.renderpearl.WorldFrameData;
import net.minecraft.client.renderer.oit.OitStage;

/** Identifies the queues collected from Minecraft world callbacks. */
public enum WorldRenderQueue {
    SKY(100),
    SOLID_FEATURES(210),
    TRANSLUCENT_BEFORE_TERRAIN(300, 10),
    TRANSLUCENT_AFTER_TERRAIN(320),
    CLOUDS(330, 40),
    WEATHER(340, 30),
    WORLD_BORDER(350, 20),
    WATER_MASK(390),
    OUTLINE(700),
    SEE_THROUGH(710),
    ALWAYS_ON_TOP(720),
    VIEW_MODEL(WorldFrameData.VIEW_MODEL_QUEUE);

    private final int queue, stageOffset;

    WorldRenderQueue(int queue) {
        this(queue, -1);
    }
    WorldRenderQueue(int queue, int stageOffset) {
        this.queue = queue;
        this.stageOffset = stageOffset;
    }

    public int queue() {
        return queue;
    }
    public int queue(OitStage stage) {
        if (stage == null)
            return queue;
        if (stageOffset < 0)
            throw new IllegalArgumentException(name() + " has no OIT stage");
        return 400 + 100 * stage.ordinal() + stageOffset;
    }
    public void mark(RenderPass pass) {
        LucioraGpuDevice.markWorldQueue(pass, queue);
    }
    public void mark(RenderPass pass, OitStage stage) {
        LucioraGpuDevice.markWorldQueue(pass, queue(stage));
    }
}
