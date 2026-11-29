package dev.raynium.client.pipeline;

/** Controls collection of Minecraft's OIT geometry during the world node. */
public final class WorldRenderPassScope {
    private static final ScopedValue<Boolean> WORLD_OIT = ScopedValue.newInstance();

    private WorldRenderPassScope() {}

    public static boolean collectingOit() {
        return WORLD_OIT.isBound();
    }

    public static void runOit(Runnable stages) {
        ScopedValue.where(WORLD_OIT, true).run(stages);
    }
}
