package dev.luciora.diagnostics;

import java.lang.foreign.MemorySegment;
import java.util.List;
import java.util.function.Consumer;

public record SceneTelemetry(long frame, long epoch, long accepted, long errors, int heaps, int sections,
                             int compact, int translucent, long faces, long solid, long culled,
                             int lit, int vfx, int ui, int viewModel, int gui, int semantic, int opaque,
                             int projectionMatches, int inlineGlint, int opaqueOit, int stageOne, int skipped,
                             int extraLit, int extraHand, long rigidQuads, long particleQuads, long fallbackQuads,
                             int materialCount, int taggedSemanticDraws, int taggedRigidInstances,
                             int pbrAtlasFlags, long normalAtlas, long specularAtlas) {
    /** Read-only face stream in the physical order of the corresponding mesh. */
    public interface TaggedMesh {
        long[] luciora$faceTags();
    }

    public interface Materials {
        List<SurfaceMaterial> entries();
        int block(int stateId);
        int fluid(int fluidId);
        int equipment(String asset);
        int item(int itemId);
    }

    private static volatile Materials materials;

    public static void publishMaterials(Materials table) {
        materials = table;
    }

    public static Materials materials() {
        return materials;
    }

    private static volatile SceneTelemetry current;
    private static Consumer<Geometry> observer;

    /** Read-only ABI streams. The render thread lends these segments only for the synchronous callback. */
    public record Geometry(MemorySegment draws, int drawStride, MemorySegment rigid, int rigidStride,
                           MemorySegment particles, int particleStride) {
    }

    public static void observeGeometry(Consumer<Geometry> listener) {
        observer = listener;
    }

    public static Consumer<Geometry> geometryObserver() {
        return observer;
    }

    public static void publish(SceneTelemetry snapshot) {
        current = snapshot;
    }

    public static SceneTelemetry latest() {
        return current;
    }
}
