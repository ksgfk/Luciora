package dev.luciora.diagnostics;

public record SceneTelemetry(long frame, long epoch, long accepted, long errors, int heaps, int sections,
                             int compact, int translucent, long faces, long solid, long culled,
                             int lit, int vfx, int ui, int viewModel, int gui, int semantic, int opaque,
                             int projectionMatches, int inlineGlint, int opaqueOit, int stageOne, int skipped) {
    private static volatile SceneTelemetry current;

    public static void publish(SceneTelemetry snapshot) {
        current = snapshot;
    }

    public static SceneTelemetry latest() {
        return current;
    }
}
