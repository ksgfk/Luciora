package dev.raynium.harness.validation;

import dev.raynium.harness.mixin.validation.VisualValidationOcclusionAccessor;
import dev.raynium.harness.mixin.validation.VisualValidationSectionTrackerAccessor;
import java.util.ArrayList;
import java.util.List;
import net.minecraft.client.Minecraft;
import net.minecraft.client.SectionUpdateTracker;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.CompiledSectionMesh;
import net.minecraft.client.renderer.chunk.SectionMesh;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSection;
import net.minecraft.util.Util;

final class WireframeTerrainWarmup {
    private static final int STABLE_FRAMES = 24;
    private static final ChunkSectionLayer[] LAYERS = ChunkSectionLayer.values();

    private final boolean originalSmartCull;
    private boolean warming = true;
    private int loadedColumns = -1;
    private int stableFrames;
    private List<VisibleSection> visibleSections = List.of();

    WireframeTerrainWarmup(Minecraft client) {
        originalSmartCull = client.smartCull;
        client.smartCull = false;
        client.levelRenderer.sectionOcclusionGraph().invalidate();
    }

    boolean ready(Minecraft client) {
        var renderer = client.levelRenderer;
        var dispatcher = renderer.sectionRenderDispatcher();
        var graph = (VisualValidationOcclusionAccessor)renderer.sectionOcclusionGraph();
        var update = graph.rayniumHarness$fullUpdateTask();
        if (dispatcher == null || ((VisualValidation.TerrainTasks)dispatcher).rayniumHarness$hasActiveTerrainTasks() ||
            graph.rayniumHarness$needsFullUpdate() || graph.rayniumHarness$needsFrustumUpdate().get() ||
            (update != null && !update.isDone())) {
            stableFrames = 0;
            return false;
        }

        var tracker = ((VisualValidationSectionTrackerAccessor)client.levelExtractor).rayniumHarness$sectionUpdateTracker();
        if (tracker == null) {
            stableFrames = 0;
            return false;
        }

        var snapshot = new ArrayList<VisibleSection>();
        long now = Util.getMillis();
        long fade = Util.toMillis(client.options.chunkSectionFadeInTime().get());
        dispatcher.lock();
        try {
            for (var section : renderer.visibleSections()) {
                var mesh = section.getSectionMesh();
                if (!sectionReady(client, tracker, section, mesh, now, fade)) {
                    stableFrames = 0;
                    return false;
                }
                snapshot.add(new VisibleSection(section.getSectionNode(), indexCount(mesh, ChunkSectionLayer.SOLID),
                                                indexCount(mesh, ChunkSectionLayer.CUTOUT), indexCount(mesh, ChunkSectionLayer.TRANSLUCENT)));
            }
        } finally {
            dispatcher.unlock();
        }

        int columns = graph.rayniumHarness$loadedChunks().size();
        stableFrames = columns == loadedColumns && snapshot.equals(visibleSections) ? stableFrames + 1 : 1;
        loadedColumns = columns;
        visibleSections = snapshot;
        if (stableFrames < STABLE_FRAMES)
            return false;
        if (warming) {
            restore(client);
            stableFrames = 0;
            return false;
        }
        return true;
    }

    private static boolean sectionReady(Minecraft client, SectionUpdateTracker tracker, RenderSection section,
                                        SectionMesh mesh, long now, long fade) {
        if (mesh == CompiledSectionMesh.UNCOMPILED)
            return !tracker.hasAllNeighbors(client.level, section.getSectionNode());
        if (!(mesh instanceof CompiledSectionMesh compiled))
            return true;
        for (var layer : LAYERS) {
            var draw = mesh.getSectionDraw(layer);
            if (draw != null && (section.getVisibility(now, fade) != 1.0f || !compiled.isVertexBufferUploaded(layer) ||
                                 (draw.hasCustomIndexBuffer() && !compiled.isIndexBufferUploaded(layer))))
                return false;
        }
        return true;
    }

    private static int indexCount(SectionMesh mesh, ChunkSectionLayer layer) {
        var draw = mesh.getSectionDraw(layer);
        return draw == null ? 0 : draw.indexCount();
    }

    int loadedColumns() {
        return loadedColumns;
    }

    int visibleSectionCount() {
        return visibleSections.size();
    }

    String waitingFor() {
        return warming ? "wireframe terrain meshes" : "restored wireframe terrain visibility";
    }

    void restore(Minecraft client) {
        if (warming) {
            client.smartCull = originalSmartCull;
            client.levelRenderer.sectionOcclusionGraph().invalidate();
            warming = false;
        }
    }

    private record VisibleSection(long node, int solid, int cutout, int translucent) {
    }
}
