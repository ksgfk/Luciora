package dev.luciora.harness;

import com.mojang.blaze3d.systems.RenderSystem;
import dev.luciora.diagnostics.SceneTelemetry;
import net.minecraft.client.renderer.GameRenderer;
import org.slf4j.LoggerFactory;

/** Change only the per-frame render state. Recreating the dispatcher would hide stale visibility keys. */
public final class TranslucencyProbe {
    private enum Mode {
        ORDERED, OIT, WIREFRAME, PASSTHROUGH
    }

    private static final Mode[] ROUTE = {Mode.ORDERED, Mode.OIT, Mode.OIT, Mode.ORDERED, Mode.WIREFRAME,
            Mode.WIREFRAME, Mode.ORDERED, Mode.PASSTHROUGH, Mode.PASSTHROUGH, Mode.ORDERED, Mode.ORDERED};
    private static int step = -1;
    private static long epoch;
    private static String original;

    private TranslucencyProbe() {
    }

    static void start() {
        epoch = SceneTelemetry.latest().epoch();
        original = device().worldPipeline();
        step = 0;
    }

    private static SceneTelemetry.PipelineControl device() {
        return (SceneTelemetry.PipelineControl) RenderSystem.getDevice();
    }

    public static void beforeRender(GameRenderer game) {
        if (step < 0 || step >= ROUTE.length) {
            return;
        }
        var mode = ROUTE[step];
        var state = game.gameRenderState();
        state.optionsRenderState.improvedTransparency = mode == Mode.OIT;
        state.levelRenderState.renderWireframeTerrain = mode == Mode.WIREFRAME;
        String target = mode == Mode.PASSTHROUGH ? "luciora:passthrough" : original;
        if (!target.equals(device().worldPipeline())) {
            device().setActiveWorldRenderer(target);
        }
    }

    static void verify(SceneTelemetry stats) {
        if (step < 0 || step >= ROUTE.length) {
            return;
        }
        var mode = ROUTE[step];
        long expected = mode == Mode.ORDERED ? 1 : stats.translucent();
        if (stats.epoch() != epoch || stats.translucent() < 2 || DrawAudit.translucentRecords != expected) {
            throw new IllegalStateException("Step " + step + " " + mode + " expected " + expected
                    + " translucent records, got " + DrawAudit.translucentRecords + " " + stats);
        }
        if (++step == ROUTE.length) {
            LoggerFactory.getLogger("SceneProbe").info("Translucency switches verified in epoch {}", epoch);
        }
    }
}
