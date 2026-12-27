package dev.luciora.diagnostics;

import java.lang.foreign.MemorySegment;
import java.util.List;
import java.util.function.Consumer;
import java.util.function.Supplier;

public record SceneTelemetry(long frame, long epoch, long accepted, long errors, int heaps, int sections, int compact, int translucent, long faces, long solid, long culled, int lit, int vfx, int ui, int viewModel, int gui, int semantic, int opaque, int projectionMatches, int inlineGlint, int opaqueOit, int stageOne, int skipped, int extraLit, int extraHand, long rigidQuads, long particleQuads, long fallbackQuads, int materialCount, int taggedSemanticDraws, int taggedRigidInstances, int pbrAtlasFlags, long normalAtlas, long specularAtlas, int residentSections) {
    public static final boolean VERIFY = Boolean.getBoolean("luciora.verify");

    public interface Materials {
        List<SurfaceMaterial> entries();
        int block(int stateId);
        int fluid(int fluidId);
        int equipment(String asset);
        int item(int itemId);
    }

    private static volatile Supplier<String> contract = () -> "unavailable";

    public static void contract(Supplier<String> reporter) {
        contract = reporter;
    }

    public static String status() {
        return contract.get();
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

    private static volatile boolean sceneSinkActive;

    public static void sceneSinkActive(boolean active) {
        sceneSinkActive = active;
    }

    public static boolean sceneSinkActive() {
        return sceneSinkActive;
    }

    private static volatile SceneTelemetry current;
    private static Consumer<Geometry> observer;
    private static FrameObserver frames;
    private static volatile TerrainObserver terrainObserver;

    /** Coordinate-keyed terrain stage observer for verification (zero overhead when null). */
    public interface TerrainObserver {
        void extractedTerrain(long[] resident, int[] residentLayerMasks, int residentCount,
                              long[] visible, int[] visibleLayerMasks, int visibleCount,
                              int invalidVisibleIds);

        void managedMask(int mask, boolean tracksUnmanaged);

        void renderedTerrainLayer(int layerOrdinal);

        void renderedUnmanagedLayer(int layerOrdinal, int sectionDraws);
    }

    public static void observeTerrain(TerrainObserver listener) {
        terrainObserver = listener;
    }

    public static TerrainObserver terrainObserver() {
        return terrainObserver;
    }

    /** Synchronous render-thread boundaries, available with or without a native receiver. */
    public interface FrameObserver {
        default void uploading() {}

        default void geometryReady() {}

        default void uploaded() {}

        void extracting();
        void extracted(int sections, long faces, int heaps);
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
    public record Geometry(MemorySegment draws, int drawStride, MemorySegment rigid, int rigidStride, MemorySegment particles, int particleStride) {}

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
