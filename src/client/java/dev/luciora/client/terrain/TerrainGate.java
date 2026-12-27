package dev.luciora.client.terrain;

import java.util.LinkedHashSet;
import java.util.Set;

/**
 * Vetoes latch for the session. Only observation state is reset by a resource reload.
 */
public final class TerrainGate {
    private static final Set<String> EVIDENCE = new LinkedHashSet<>();
    private static Runnable pending;
    private static volatile boolean veto;
    private static volatile boolean external;

    private TerrainGate() {
    }

    public static synchronized void beforeFirstEpoch(Runnable check) {
        pending = check;
    }

    public static synchronized void verifyEpoch() {
        if (pending != null) {
            pending.run();
            pending = null;
        }
    }

    public static synchronized void veto(String reason) {
        veto = true;
        EVIDENCE.add(reason);
    }

    public static void external(String reason) {
        external = true;
        veto(reason);
    }

    public static boolean external() {
        return external;
    }

    public static boolean allowElision() {
        return !veto;
    }

    /**
     * Whole-layer replacement requires proven clean terrain extraction, dispatch, and shaders.
     */
    public static boolean allowWholeLayerTakeover() {
        return !veto && !external;
    }

    public static synchronized String evidence() {
        return EVIDENCE.isEmpty() ? "none" : String.join(", ", EVIDENCE);
    }
}
