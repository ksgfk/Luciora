package dev.luciora.harness;

import dev.luciora.diagnostics.SceneTelemetry;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.GameRenderer;
import org.slf4j.LoggerFactory;

/**
 * Verifies same-epoch native wireframe switching and startup-locked Improved Transparency.
 */
public final class TranslucencyProbe {
    private enum Mode {ORDERED, WIREFRAME, LOCKED_OIT}

    private static final Mode[] ROUTE = {
        Mode.ORDERED,
        Mode.WIREFRAME,
        Mode.WIREFRAME,
        Mode.ORDERED,
        Mode.LOCKED_OIT,
        Mode.LOCKED_OIT,
        Mode.ORDERED,
        Mode.ORDERED
    };
    private static int step = -1;
    private static long epoch;
    private static boolean originalOption;

    private TranslucencyProbe() {
    }

    static void start() {
        epoch = SceneTelemetry.latest().epoch();
        originalOption = Minecraft.getInstance().options.improvedTransparency().get();
        step = 0;
    }

    public static void beforeRender(GameRenderer game) {
        if (step < 0 || step >= ROUTE.length) {
            return;
        }
        var mode = ROUTE[step];
        var state = game.gameRenderState();
        var client = Minecraft.getInstance();
        boolean wantOit = mode == Mode.LOCKED_OIT;
        if (client.options.improvedTransparency().get() != wantOit) {
            client.options.improvedTransparency().set(wantOit);
        }
        client.options.extractRenderState(state.optionsRenderState);
        state.levelRenderState.renderWireframeTerrain = mode == Mode.WIREFRAME;
    }

    static void verify(SceneTelemetry stats) {
        if (step < 0 || step >= ROUTE.length) {
            return;
        }
        var mode = ROUTE[step];
        // Native wireframe stays on ManagedTerrain; startup-locked Improved Transparency ignores runtime OIT toggles.
        long expected = 1;
        if (stats.epoch() != epoch || stats.translucent() < 2 || DrawAudit.translucentRecords != expected) {
            throw new IllegalStateException("Step " + step + " " + mode + " expected " + expected + " translucent records, got " + DrawAudit.translucentRecords + " " + stats);
        }
        if (++step == ROUTE.length) {
            Minecraft.getInstance().options.improvedTransparency().set(originalOption);
            LoggerFactory.getLogger("SceneProbe").info("Translucency switches verified in epoch {}", epoch);
        }
    }
}
