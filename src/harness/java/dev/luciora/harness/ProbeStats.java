package dev.luciora.harness;

import static java.lang.foreign.ValueLayout.JAVA_LONG;

import dev.luciora.diagnostics.ExtractionProfile;
import dev.luciora.diagnostics.LucioraTelemetry;
import dev.luciora.diagnostics.SceneTelemetry;

import java.lang.foreign.MemorySegment;
import java.util.Collections;
import java.util.IdentityHashMap;
import java.util.Set;

import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;

/**
 * Only loaded in the native probe. Reference runs omit all Luciora production classes.
 */
public final class ProbeStats {
    private static final Set<Object> HEAPS = Collections.newSetFromMap(new IdentityHashMap<>());
    private static final ChunkSectionLayer[] LAYERS = ChunkSectionLayer.values();
    private static long faces;
    private static long solid;
    private static int sections;
    private static int translucent;
    private static long audited;
    private static long rigid;
    private static long particles;
    private static long depthCalls;
    private static long depthRecords;
    private static long solidDepthPasses;
    private static long cutoutDepthPasses;
    private static long terrainCalls;
    private static long translucentCalls;
    private static long translucentRecords;

    static {
        if (Boolean.getBoolean("luciora.world.managed")) {
            LucioraTelemetry.setListener(new LucioraTelemetry.TelemetryListener() {
                @Override
                public boolean isMeasuring() {
                    return true;
                }

                @Override
                public void retired(MemorySegment record) {
                    terrainCalls += record.get(JAVA_LONG, 88);
                    translucentRecords += record.get(JAVA_LONG, 320);
                    translucentCalls += record.get(JAVA_LONG, 328);
                    depthCalls += record.get(JAVA_LONG, 248);
                    depthRecords += record.get(JAVA_LONG, 256);
                    rigid += record.get(JAVA_LONG, 264);
                    particles += record.get(JAVA_LONG, 272);
                }

                @Override
                public void pass(String name, long ns) {
                    if ("Depth.VanillaPacked".equals(name)) {
                        solidDepthPasses++;
                    } else if ("Depth.Cutout".equals(name)) {
                        cutoutDepthPasses++;
                    }
                }
            });
        }
    }

    static long terrainCalls() {
        return terrainCalls;
    }

    static long depthCalls() {
        return depthCalls;
    }

    static long depthRecords() {
        return depthRecords;
    }

    static long solidDepthPasses() {
        return solidDepthPasses;
    }

    static long cutoutDepthPasses() {
        return cutoutDepthPasses;
    }

    static String verifyRetired() {
        String counts = "terrain=" + terrainCalls + " depth=" + depthCalls + " depthRecords=" + depthRecords + " rigid=" + rigid + " particles=" + particles + " translucentMdi=" + translucentCalls + " translucentRecords=" + translucentRecords;
        boolean terrainRegression = Boolean.getBoolean("luciora.harness.terrainRegression");
        if (Boolean.getBoolean("luciora.world.managed") && System.getProperty("luciora.harness.conflict") == null) {
            boolean ordered = !SceneProbe.SODIUM && !Boolean.getBoolean("luciora.harness.oit") && contract().contains(" L3 ") && !contract().contains("pipeline=luciora:passthrough");
            if (ordered != (translucentCalls > 0) || ordered != (translucentRecords > 0)) {
                throw new IllegalStateException("Unexpected ordered terrain coverage " + counts);
            }
        }
        boolean expectNoManagedTerrain = SceneProbe.SODIUM || ConflictProbe.vetoesBeforeWorld();
        boolean missingEntities = !terrainRegression && (rigid == 0 || particles == 0);
        if (Boolean.getBoolean("luciora.world.managed") && ((expectNoManagedTerrain ? terrainCalls != 0 : terrainCalls == 0) || missingEntities || (!expectNoManagedTerrain && (SceneTelemetry.depthViews() > 0) != (depthCalls > 0)))) {
            throw new IllegalStateException("Incomplete managed frame coverage " + counts);
        }
        return counts;
    }

    static String contract() {
        return SceneTelemetry.status();
    }

    private ProbeStats() {
    }

    /**
     * Independently resolve vanilla's current allocations under its draw group lock.
     */
    public static void inspect(LevelRenderer renderer) {
        begin();
        inspectVanilla(renderer);
    }

    public static void begin() {
        SceneTelemetry.observeGeometry(GeometryAudit::inspect);
        DrawAudit.begin();
        HEAPS.clear();
        faces = 0;
        solid = 0;
        sections = 0;
        translucent = 0;
    }

    static void section() {
        sections++;
    }

    static void layer(Object vertices, Object tags, Object indices, int count, boolean opaque, boolean transparent) {
        HEAPS.add(vertices);
        if (tags != null) {
            HEAPS.add(tags);
        }
        if (indices != null) {
            HEAPS.add(indices);
        }
        faces += count;
        if (opaque) {
            solid += count;
        }
        if (transparent) {
            translucent++;
        }
    }

    private static void inspectVanilla(LevelRenderer renderer) {
        var dispatcher = renderer.sectionRenderDispatcher();
        for (var section : renderer.visibleSections()) {
            var mesh = section.getSectionMesh();
            boolean visible = false;
            for (var layer : LAYERS) {
                var draw = mesh.getSectionDraw(layer);
                if (draw == null) {
                    continue;
                }
                var slice = dispatcher.getRenderSectionSlice(mesh, layer);
                if (slice == null || draw.hasCustomIndexBuffer() && slice.indexBuffer() == null) {
                    continue;
                }
                visible = true;
                layer(slice.vertexBuffer(), null, draw.hasCustomIndexBuffer() ? slice.indexBuffer() : null, draw.indexCount() / 6, layer == ChunkSectionLayer.SOLID, layer == ChunkSectionLayer.TRANSLUCENT);
            }
            if (visible) {
                sections++;
            }
        }
    }

    public static void verify() {
        DrawAudit.end();
        var stats = SceneTelemetry.latest();
        if (stats == null) {
            return;
        }
        TranslucencyProbe.verify(stats);
        TerrainRegressionProbe.afterRenderLevel();
        ConflictProbe.afterRenderLevel();
        if (ConflictProbe.vetoesBeforeWorld() && !SceneProbe.SODIUM && stats.culled() != 0) {
            throw new IllegalStateException("P2-01 REGRESSION: fallback path mutated vanilla face buckets after veto: " + stats);
        }
        boolean expectPbr = SceneProbe.PBR && ExtractionProfile.current().pbrAtlases();
        if (stats.pbrAtlasFlags() != (expectPbr ? 3 : 0) || (stats.normalAtlas() != 0) != expectPbr || (stats.specularAtlas() != 0) != expectPbr || expectPbr && stats.normalAtlas() == stats.specularAtlas()) {
            throw new IllegalStateException("Unexpected PBR atlas handles or flags " + stats);
        }
        // All lit draws in this fixture use exactly one main projection. Opaque matches count UBO slots.
        int sources = stats.semantic() - stats.extraLit() - stats.extraHand();
        if (DrawAudit.semanticQuads != stats.rigidQuads() + stats.particleQuads() + stats.fallbackQuads() || DrawAudit.semanticCalls != sources) {
            throw new IllegalStateException("Vanilla semantic draws=" + DrawAudit.semanticCalls + " quads=" + DrawAudit.semanticQuads + " received " + stats);
        }
        if (DrawAudit.raw != sources + stats.opaque() + stats.skipped() || DrawAudit.matches != stats.lit() - stats.extraLit() + stats.projectionMatches() || DrawAudit.viewModel != stats.viewModel() - stats.extraHand() || DrawAudit.depthBounds != stats.stageOne() || DrawAudit.later != stats.skipped()) {
            throw new IllegalStateException("Frontend calls=" + DrawAudit.raw + " projection=" + DrawAudit.matches + " hand=" + DrawAudit.viewModel + " OIT=" + DrawAudit.depthBounds + "/" + DrawAudit.later + " " + stats);
        }
        if (!GeometryAudit.matches(stats) || stats.materialCount() != SceneTelemetry.materials().entries().size() || stats.frame() != ++audited || stats.errors() != 0 || stats.gui() != 0 || stats.lit() + stats.vfx() + stats.ui() + stats.viewModel() != stats.semantic() + stats.opaque() || stats.residentSections() < stats.sections() || SceneProbe.SODIUM && stats.residentSections() != 0 || !Boolean.getBoolean("luciora.harness.exclusive") && (stats.heaps() != HEAPS.size() || stats.sections() != sections || stats.faces() != faces || stats.solid() != solid || stats.translucent() != translucent)) {
            throw new IllegalStateException("Frontend frame " + audited + " had " + HEAPS.size() + " heaps, " + sections + " sections, " + translucent + " translucent, " + faces + " faces, " + solid + " solid. Received " + stats);
        }
    }

    static long readyFrame(int phase) {
        SceneTelemetry stats = SceneTelemetry.latest();
        if (stats == null) {
            return 0;
        }
        if (stats.errors() != 0 || stats.accepted() != stats.frame() || stats.culled() > stats.faces() || stats.solid() > stats.faces() || stats.compact() > stats.sections()) {
            throw new IllegalStateException("Invalid frame " + stats);
        }
        if (!SceneProbe.SODIUM && (stats.heaps() < 2 || stats.sections() < 10 || stats.compact() == 0 || stats.solid() == 0 || (phase >= 4 && phase <= 5 && stats.translucent() == 0))) {
            return 0;
        }
        if (phase == 9 && ((ExtractionProfile.current().materials() ? stats.taggedRigidInstances() < 6 : stats.rigidQuads() == 0) || stats.inlineGlint() < 1 || stats.ui() < 1 || stats.lit() < 2 || stats.viewModel() < 1 || stats.vfx() < 1 || stats.projectionMatches() < 1 || stats.semantic() < 2 || stats.opaque() < 1 || (Boolean.getBoolean("luciora.harness.oit") ? stats.stageOne() == 0 || stats.skipped() + DrawAudit.inputPasses != 2 * stats.stageOne() : stats.stageOne() != 0 || stats.skipped() != 0 || DrawAudit.inputPasses != 0))) {
            return 0;
        }
        return stats.frame();
    }

    static String summary() {
        var stats = SceneTelemetry.latest();
        double culledPct = stats.faces() == 0 ? 0.0 : 100.0 * stats.culled() / stats.faces();
        return stats + " " + GeometryAudit.summary() + " audited=" + audited + " culled=" + culledPct + "%";
    }
}
