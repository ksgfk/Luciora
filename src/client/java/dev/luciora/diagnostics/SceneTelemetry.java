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
                             int pbrAtlasFlags, long normalAtlas, long specularAtlas, int residentSections, int constantTagLayers) {
    public static final boolean VERIFY = Boolean.getBoolean("luciora.verify");

    /** Read-only face stream in the physical order of the corresponding mesh. */
    public interface TaggedMesh {
        long[] luciora$faceTags();
    }

    /** Physical page identity is borrowed for the current render frame. */
    public interface TaggedStorage {
        Object luciora$tagBuffer(int section);
    }

    public interface Materials {
        List<SurfaceMaterial> entries();
        int block(int stateId);
        int fluid(int fluidId);
        int equipment(String asset);
        int item(int itemId);
    }

    private static int depthViews;

    public static void depthViews(int count) {
        if (count < 0 || count > 4) {
            throw new IllegalArgumentException("Invalid depth view count");
        }
        depthViews = count;
    }

    public static int depthViews() {
        return depthViews;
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
    private static FrameObserver frames;

    /** Synchronous render-thread boundaries, available with or without a native receiver. */
    public interface FrameObserver {
        void extracting();
        void extracted(int sections, long faces, int heaps, int tagPages);
        void submitting();
        void submitted(long errors);
    }

    public static void observeFrames(FrameObserver listener) {
        frames = listener;
    }

    public static FrameObserver frameObserver() {
        return frames;
    }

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
