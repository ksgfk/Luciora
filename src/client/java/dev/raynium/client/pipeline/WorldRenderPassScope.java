package dev.raynium.client.pipeline;

import com.mojang.renderpearl.api.commands.RenderPass;
import java.util.function.Supplier;

/** Identifies world geometry when Minecraft opens its normal RenderPearl pass. */
public final class WorldRenderPassScope {
    private static final ScopedValue<Boolean> GEOMETRY = ScopedValue.newInstance();
    private static final ScopedValue<Boolean> WORLD_OIT = ScopedValue.newInstance();

    private WorldRenderPassScope() {}

    public static boolean collecting() { return GEOMETRY.isBound(); }
    public static boolean collectingOit() { return WORLD_OIT.isBound(); }

    public static RenderPass open(Supplier<RenderPass> create) {
        return ScopedValue.where(GEOMETRY, true).call(create::get);
    }

    public static void runOit(Runnable stages) { ScopedValue.where(WORLD_OIT, true).run(stages); }

}
