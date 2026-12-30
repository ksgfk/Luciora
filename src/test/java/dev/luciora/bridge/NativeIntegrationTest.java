package dev.luciora.bridge;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import dev.luciora.bridge.DrawWriter.Command;
import dev.luciora.bridge.DrawWriter.Material;
import dev.luciora.bridge.DrawWriter.Raster;
import dev.luciora.bridge.DrawWriter.Slice;
import dev.luciora.bridge.DrawWriter.Surface;
import dev.luciora.bridge.SceneFrameWriter.TerrainUploadPhase;
import dev.luciora.diagnostics.SurfaceMaterial;
import dev.luciora.diagnostics.SurfaceMaterial.Archetype;
import dev.luciora.diagnostics.SurfaceMaterial.Translucency;
import dev.luciora.diagnostics.SurfaceMaterial.Wind;

import java.io.IOException;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.util.Collections;
import java.util.List;

import org.junit.jupiter.api.AfterEach;
import org.junit.jupiter.api.BeforeEach;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.Test;

@Tag("native")
final class NativeIntegrationTest {
    private static final int TERRAIN = SceneFrameWriter.FRAME_SIZE;
    private static final int SECTION = TERRAIN + SceneFrameWriter.TERRAIN_SIZE;
    private static final SceneFrameWriter.Atlases ATLAS = new SceneFrameWriter.Atlases(1, 0, 0, 1024, 512, 5);
    private static final int SOLID = SECTION + 56;
    private static final int TRANSLUCENT = SOLID + SceneFrameWriter.LAYER_SIZE;
    private final SceneFrameWriter writer = new SceneFrameWriter();
    private NativeBindings bindings;
    private NativeSceneSink sink;

    @BeforeEach
    void start() throws IOException {
        bindings = NativeBindings.load(NativePlatform.current()).orElseThrow();
        sink = bindings.createSceneSink();
        sink.registerTexture(1);
        sink.registerTexture(2);
        sink.registerBuffer(3, 384);
        sink.registerBuffer(4, 160);
        sink.registerBuffer(5, 20);
    }

    @AfterEach
    void stop() throws IOException {
        writer.close();
        sink.close();
        bindings.close();
    }

    private void frame(long index, int x, int y, int z) {
        writer.begin(index, 3, 1, ATLAS, 2);
        writer.view(new float[48], x, y, z, 0.5F, 0.5F, 0.5F, new float[8], 0.75F, true);
        writer.visibleSection(1, 8);
        writer.upsertSection(1, -16, 32, 0, 1000, new float[]{0, 0, 0, 16, 1, 16});
        writer.layer(0, 3, 32, 352, 0, 0, 0, 7, 42, new int[]{0, 1, 1, 1, 2, 1, 3, 1, 4, 1, 5, 1, 6, 1});
        writer.layer(2, 4, 0, 160, 5, 8, 12, 1, 6, new int[]{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1});
        writer.worldExtracted();
        writer.terrainUpload(TerrainUploadPhase.POST_WORLD);
    }

    private void visibility(long frame, long epoch, int[] removed, int... ids) {
        writer.begin(frame, epoch, ids.length, ATLAS, 2, removed, removed.length);
        writer.view(new float[48], -16, 32, 0, 0, 0, 0, new float[8], 0, false);
        for (int id : ids) {
            writer.visibleSection(id, 8);
        }
        writer.terrainUpload(TerrainUploadPhase.POST_WORLD);
        writer.worldExtracted();
    }

    @Test
    void reportsFailuresBeforeAnySuccessfulFrame() {
        assertThrows(IllegalStateException.class, () -> sink.registerBuffer(3, 384));
        assertEquals(1, sink.stats().errors());
        assertThrows(IllegalStateException.class, () -> sink.setMaterialTable(List.of()));
        assertEquals(2, sink.stats().errors());
        assertThrows(IllegalStateException.class, () -> sink.upsertRigidMesh(0, 1, new float[6], vertices(1)));
        assertEquals(3, sink.stats().errors());
        assertEquals(0, sink.stats().accepted());
        frame(1, 0, 0, 0);
        sink.submit(writer);
        assertEquals(3, sink.stats().errors());
    }

    @Test
    void retainsAcrossFramesAndRollsBackFailedUpdatesRemovalsAndEpochChanges() {
        frame(1, 1, 31, 17);
        sink.submit(writer);
        visibility(2, 3, new int[0], 1);
        sink.submit(writer);
        var saved = sink.stats();
        assertEquals(8, saved.faces());
        assertEquals(0, saved.culled());
        assertEquals(1, saved.residentSections());
        long errors = saved.errors();
        for (int flags : new int[]{0, 1}) {
            for (int[] ids : new int[][]{{1, 1}, {0}, {2}, {-1}}) {
                visibility(3, 3, new int[0], ids);
                writer.packet().set(JAVA_INT, 464, flags);
                assertThrows(IllegalStateException.class, () -> sink.submit(writer));
            }
            visibility(3, 4, new int[0], 1);
            writer.packet().set(JAVA_INT, 464, flags);
            assertThrows(IllegalStateException.class, () -> sink.submit(writer));
            visibility(3, 3, new int[]{1}, 1);
            writer.packet().set(JAVA_INT, 464, flags);
            assertThrows(IllegalStateException.class, () -> sink.submit(writer));
            frame(3, 0, 0, 0);
            writer.packet().set(JAVA_INT, 464, flags);
            writer.packet().set(JAVA_INT, SECTION + 48, 1);
            array(writer.packet(), TERRAIN + 24, 4).set(JAVA_INT, 0, 2);
            assertThrows(IllegalStateException.class, () -> sink.submit(writer));
            var current = sink.stats();
            errors += 7;
            assertEquals(errors, current.errors());
            assertEquals(saved.frame(), current.frame());
            assertEquals(saved.epoch(), current.epoch());
            assertEquals(saved.accepted(), current.accepted());
            assertEquals(saved.residentSections(), current.residentSections());
            assertEquals(saved.sections(), current.sections());
            assertEquals(saved.faces(), current.faces());
            assertEquals(saved.culled(), current.culled());
            assertEquals(saved.heaps(), current.heaps());
        }
        visibility(3, 3, new int[0], 1);
        sink.submit(writer);
        assertEquals(8, sink.stats().faces());
        frame(4, 0, 0, 0);
        writer.packet().set(JAVA_INT, SECTION + 48, 1);
        sink.submit(writer);
        assertEquals(7, sink.stats().faces());
        visibility(5, 3, new int[]{1});
        sink.submit(writer);
        assertEquals(0, sink.stats().residentSections());
        frame(6, 0, 0, 0);
        sink.submit(writer);
        visibility(7, 4, new int[0]);
        sink.submit(writer);
        assertEquals(0, sink.stats().residentSections());
    }

    @Test
    void reusesRemovedSlotInSameFrameAndSurvivesResourceRegistryChurn() {
        frame(1, 0, 0, 0);
        sink.submit(writer);
        for (int i = 6; i < 2048; i++) {
            sink.registerBuffer(i, 384);
        }
        for (int i = 6; i < 2048; i += 2) {
            sink.unregister(i);
        }
        visibility(2, 3, new int[]{1}, 1);
        writer.upsertSection(1, 0, 0, 0, 0, new float[]{0, 0, 0, 1, 1, 1});
        writer.layer(1, 2047, 0, 160, 0, 0, 0, 1, 6, new int[]{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1});
        writer.worldExtracted();
        sink.submit(writer);
        assertEquals(1, sink.stats().residentSections());
        assertEquals(1, sink.stats().faces());
        assertEquals(1, sink.stats().heaps());
        for (int i = 2047; i >= 7; i -= 2) {
            sink.unregister(i);
        }
        visibility(3, 3, new int[0], 1);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        assertEquals(1, sink.stats().errors());
        assertEquals(2, sink.stats().frame());
    }

    @Test
    void rejectsRetiredRetainedBuffersEvenWithoutAudit() {
        frame(1, 0, 0, 0);
        sink.submit(writer);
        sink.unregister(3);
        visibility(2, 3, new int[0], 1);
        writer.packet().set(JAVA_INT, 464, 0);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        assertEquals(1, sink.stats().accepted());
    }

    @Test
    void rejectsReservedLutFlagUnknownFlagsAndInvalidTakeover() {
        frame(1, 0, 0, 0);
        assertEquals(0L, writer.packet().get(JAVA_LONG, TERRAIN + 112));
        assertEquals(0, writer.packet().get(JAVA_INT, TERRAIN + 120));
        assertEquals(0, writer.packet().get(JAVA_INT, TERRAIN + 124));
        writer.terrainCapabilities(1 << 6, 1);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        writer.terrainCapabilities(1 << 12, 1);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        writer.terrainCapabilities(0, 3);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        writer.terrainCapabilities(0, 1);
        sink.submit(writer);
        assertEquals(3, sink.stats().errors());
    }

    @Test
    void debugAlwaysAuditsAndReleaseHonorsTheFrameFlag() {
        frame(1, 0, 0, 0);
        assertEquals(1, writer.packet().get(JAVA_INT, 464));
        for (int offset : new int[]{464, 468, TERRAIN + 108, SECTION + 52, TERRAIN + 80}) {
            int original = writer.packet().get(JAVA_INT, offset);
            writer.packet().set(JAVA_INT, offset, offset == SECTION + 52 ? 0 : 2);
            assertThrows(IllegalStateException.class, () -> sink.submit(writer));
            writer.packet().set(JAVA_INT, offset, original);
        }
        writer.packet().set(JAVA_FLOAT, 36, Float.NaN);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        writer.packet().set(JAVA_INT, 464, 0);
        if ("Release".equals(System.getProperty("luciora.native.configuration"))) {
            sink.submit(writer);
            assertEquals(8, sink.stats().faces());
        } else {
            assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        }
    }

    @Test
    void roundTripsMultipleHeapsAndCameraMasks() {
        frame(1, 1, 31, 17);
        long address = writer.packet().address();
        sink.submit(writer);
        assertEquals(new NativeSceneSink.Stats(1, 1, 3, 1, 0, 8, 7, 3, 3, 0b1011001, 1, 1, NativeSceneSink.DrawStats.EMPTY, new NativeSceneSink.QuadStats(0, 0, 0), 1, 0, 0, 0, 1), sink.stats());
        frame(2, -16, 32, 0);
        assertEquals(address, writer.packet().address());
        sink.submit(writer);
        assertEquals(127, sink.stats().visibleMask());
        assertEquals(0, sink.stats().culled());
        frame(3, -17, 33, -1);
        sink.submit(writer);
        assertEquals(0b1100110, sink.stats().visibleMask());
        assertEquals(3, sink.stats().culled());
        assertEquals(0, sink.stats().errors());
    }

    @Test
    void rejectsInvalidLayoutOrderingAndBucketGapsWithoutPublishing() {
        frame(1, 0, 0, 0);
        sink.submit(writer);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        int[] offsets = {0, 4, 24, 28, 32, TERRAIN, TERRAIN + 4, TERRAIN + 56, TERRAIN + 60, TERRAIN + 64, SECTION, SECTION + 48, SOLID, SOLID + 56, SOLID + 60, SOLID + 64, SOLID + 68, SOLID + 80, SOLID + 124};
        for (int offset : offsets) {
            frame(2, 0, 0, 0);
            writer.packet().set(JAVA_INT, offset, 0);
            assertThrows(IllegalStateException.class, () -> sink.submit(writer), "offset " + offset);
        }
        assertEquals(1, sink.stats().frame());
        assertEquals(offsets.length + 1, sink.stats().errors());
        frame(2, 0, 0, 0);
        sink.submit(writer);
        assertEquals(offsets.length + 1, sink.stats().errors());
        assertEquals(3, sink.stats().heaps());
    }

    @Test
    void rejectsOutOfBoundsOverflowAndWrongResourceKinds() {
        for (long[] change : new long[][]{{SOLID + 16, 48}, {SOLID + 16, -16}, {SOLID + 8, 2}, {TRANSLUCENT + 40, 10}, {TRANSLUCENT + 48, 11}, {TRANSLUCENT + 32, 0}, {TERRAIN + 8, 3}, {TERRAIN + 16, 0}, {TERRAIN + 32, SceneFrameWriter.SECTION_SIZE - 1}}) {
            frame(1, 0, 0, 0);
            writer.packet().set(JAVA_LONG, change[0], change[1]);
            assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        }
        assertEquals(0, sink.stats().accepted());
    }

    @Test
    void validatesIndependentCompanionAtlasesAndPreservesLastAcceptedFlags() {
        sink.registerTexture(6);
        sink.registerTexture(7);
        int index = 0;
        for (int mask = 0; mask <= 3; mask++) {
            var atlas = new SceneFrameWriter.Atlases(1, (mask & 1) != 0 ? 6 : 0, (mask & 2) != 0 ? 7 : 0, 1024, 512, 5);
            writer.begin(++index, 1, 0, atlas, 2);
            writer.view(new float[48], 0, 0, 0, 0, 0, 0, new float[8], 0, false);
            writer.worldExtracted();
            writer.terrainUpload(TerrainUploadPhase.POST_WORLD);
            var packet = writer.packet();
            assertEquals(atlas.normal(), packet.get(JAVA_LONG, TERRAIN + 40));
            assertEquals(atlas.specular(), packet.get(JAVA_LONG, TERRAIN + 48));
            assertEquals(1024, packet.get(JAVA_INT, TERRAIN + 56));
            assertEquals(512, packet.get(JAVA_INT, TERRAIN + 60));
            assertEquals(5, packet.get(JAVA_INT, TERRAIN + 64));
            assertEquals(0, packet.get(JAVA_INT, TERRAIN + 68));
            sink.submit(writer);
            assertEquals(mask, sink.stats().pbrAtlasFlags());
        }
        sink.unregister(6);
        for (int offset : new int[]{40, 48}) {
            for (long invalid : new long[]{3, 6, 99}) {
                frame(5, 0, 0, 0);
                writer.packet().set(JAVA_LONG, TERRAIN + offset, invalid);
                assertThrows(IllegalStateException.class, () -> sink.submit(writer));
            }
        }
        frame(5, 0, 0, 0);
        writer.packet().set(JAVA_INT, TERRAIN + 108, 1);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        assertEquals(4, sink.stats().accepted());
        assertEquals(3, sink.stats().pbrAtlasFlags());
        frame(5, 0, 0, 0);
        sink.submit(writer);
        assertEquals(0, sink.stats().pbrAtlasFlags());
    }

    @Test
    void rejectsNonFiniteProjectionAndBounds() {
        for (int offset : new int[]{36, 100, 164, 240, 252, 284, SECTION + 24}) {
            frame(1, 0, 0, 0);
            writer.packet().set(JAVA_FLOAT, offset, Float.NaN);
            assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        }
        frame(1, 0, 0, 0);
        writer.packet().set(JAVA_FLOAT, SECTION + 24, 17);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        assertEquals(0, sink.stats().accepted());
        assertEquals(8, sink.stats().errors());
        frame(1, 0, 0, 0);
        sink.submit(writer);
        assertEquals(8, sink.stats().errors());
    }

    @Test
    void growsTheStreamAndCountsSharedHeapsOnce() {
        writer.begin(1, 4, 80, ATLAS, 2);
        writer.view(new float[48], 0, 0, 0, 0, 0, 0, new float[8], 0, false);
        sink.registerBuffer(6, 80 * 160);
        for (int i = 0; i < 80; i++) {
            writer.visibleSection(i + 1, 1);
            writer.upsertSection(i + 1, i * 16, 0, 0, 1, new float[]{0, 0, 0, 16, 16, 16});
            writer.layer(1, 6, i * 160L, 160, 0, 0, 0, 1, 6, new int[]{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1});
        }
        assertThrows(IllegalStateException.class, () -> writer.upsertSection(81, 0, 0, 0, 0, new float[6]));
        writer.worldExtracted();
        writer.terrainUpload(TerrainUploadPhase.POST_WORLD);
        sink.submit(writer);
        assertEquals(1, sink.stats().heaps());
        assertEquals(80, sink.stats().sections());
        assertEquals(80, sink.stats().faces());
        writer.begin(2, 5, 0, ATLAS, 2);
        writer.view(new float[48], 0, 0, 0, 0, 0, 0, new float[8], 0, false);
        writer.worldExtracted();
        writer.terrainUpload(TerrainUploadPhase.POST_WORLD);
        sink.submit(writer);
        assertEquals(0, sink.stats().heaps());
        assertEquals(0, sink.stats().sections());
    }

    private void draws(int pairs) {
        writer.begin(1, 1, 0, ATLAS, 2);
        writer.view(new float[48], 0, 0, 0, 0, 0, 0, new float[8], 0, true);
        writer.viewModel(new float[16]);
        Slice projection = new Slice(4, 16, 64);
        writer.worldProjection(projection);
        var draws = writer.draws();
        for (int i = 0; i < pairs; i++) {
            draws.vertices(new Surface(0, new Material(0, 1, 0.1F, 3, 36), 1, 2, 1, 2, new float[36], 0.75F), 1, new Slice(3, 0, 144), new Slice(5, 8, 12), 2, 0, 4);
            draws.opaque(1, 1, new Raster(20, true, false, 3, true, 1), 1, new Command(true, 0, 0, 0, 0, 0, 1), new int[]{0, 0, 512, 256, 1, 1, 25, 25}, new Slice(3, 0, 12), 2, new Slice(5, 0, 20), new byte[]{7, 2, 1});
            draws.vertex(1, new Slice(3, 16, 128));
            draws.binding(0, 0, 0, new Slice(4, 0, 64), 0);
            draws.binding(0, 1, 2, projection, 0);
            draws.binding(2, 2, 3, new Slice(2, 0, 0), 8);
            draws.binding(0, 3, 4, projection, 0);
            draws.endOpaque(0b1010);
        }
        writer.worldExtracted();
        writer.terrainUpload(TerrainUploadPhase.POST_WORLD);
    }

    @Test
    void acceptsHandAndCustomInputAttachmentsOnlyWithTheirRequiredState() {
        writer.begin(1, 1, 0, ATLAS, 2);
        writer.view(new float[48], 0, 0, 0, 0, 0, 0, new float[8], 0, true);
        writer.worldProjection(new Slice(4, 16, 64));
        var draws = writer.draws();
        draws.vertices(new Surface(3, new Material(0, 1, 0.1F, 4, 36), 1, 0, 0, 2, new float[36], 0), 2, new Slice(3, 0, 144), Slice.EMPTY, 0, 0, 4);
        for (int stage = 1; stage <= 3; stage++) {
            draws.opaque(1, 1, new Raster(40 + stage, true, false, 3, false, 2), stage, new Command(false, 3, 1, 0, 0, 0, 1), new int[]{1, 2, 300, 400, 0, 0, 0, 0}, Slice.EMPTY, 0, Slice.EMPTY, null);
            draws.binding(3, 0, 0, new Slice(2, 0, 0), 0);
            draws.endOpaque(0);
        }
        writer.worldExtracted();
        writer.terrainUpload(TerrainUploadPhase.POST_WORLD);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        writer.viewModel(new float[16]);
        writer.packet().set(JAVA_INT, 288, 0);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        writer.packet().set(JAVA_INT, 288, 1);
        sink.submit(writer);
        assertEquals(new NativeSceneSink.DrawStats(0, 3, 0, 1, 0, 1, 3, 0, 0, 3), sink.stats().draws());
    }

    @Test
    void growsAllThreeDrawStreamsAndResolvesInteriorPointers() {
        draws(200);
        sink.submit(writer);
        assertEquals(new NativeSceneSink.DrawStats(200, 200, 0, 0, 0, 200, 200, 400, 200, 200), sink.stats().draws());
        frame(2, 0, 0, 0);
        sink.submit(writer);
        assertEquals(NativeSceneSink.DrawStats.EMPTY, sink.stats().draws());
    }

    private MemorySegment array(MemorySegment parent, long offset, long bytes) {
        return parent.get(ADDRESS, offset).reinterpret(bytes);
    }

    @Test
    void rejectsBadDrawLayoutsLifetimesAndSlices() {
        for (int[] field : new int[][]{{0, 392}, {0, 400}, {1, 0}, {1, 48}, {1, 72}, {2, 0}, {2, 152}, {2, 320}, {2, 344}, {2, 368}, {3, 0}, {3, 32}}) {
            draws(1);
            MemorySegment frame = writer.packet();
            MemorySegment opaque = array(frame, 384, DrawWriter.OPAQUE_SIZE);
            MemorySegment target = switch (field[0]) {
                case 0 -> frame;
                case 1 -> array(frame, 376, DrawWriter.SEMANTIC_SIZE);
                case 2 -> opaque;
                default -> array(opaque, 352, 4 * DrawWriter.BINDING_SIZE);
            };
            target.set(JAVA_LONG, field[1], -1L);
            assertThrows(IllegalStateException.class, () -> sink.submit(writer), "offset " + field[1]);
        }
        draws(1);
        sink.unregister(5);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        assertEquals(0, sink.stats().accepted());
    }

    @Test
    void rejectsFalseProjectionBitsIllegalPoliciesAndNonFiniteMatrices() {
        for (int[] field : new int[][]{{0, 312, 0x7fc00000}, {1, 4, 4}, {1, 8, 0}, {1, 136, 0x7fc00000}, {1, 216, 0x7fc00000}, {1, 104, 5}, {1, 80, 16}, {2, 76, 0}, {2, 4, 0}, {2, 8, 0}, {2, 364, 0b1011}, {2, 364, 0b0010}, {2, 36, 2}}) {
            draws(1);
            MemorySegment frame = writer.packet();
            MemorySegment target = switch (field[0]) {
                case 0 -> frame;
                case 1 -> array(frame, 376, DrawWriter.SEMANTIC_SIZE);
                default -> array(frame, 384, DrawWriter.OPAQUE_SIZE);
            };
            target.set(JAVA_INT, field[1], field[2]);
            assertThrows(IllegalStateException.class, () -> sink.submit(writer), "offset " + field[1]);
        }
        assertEquals(0, sink.stats().accepted());
    }

    private static float[] vertices(int quads) {
        float[] quad = {-1, -1, 0, 0, 0, 1, 0, 0, 1, -1, 0, 0, 0, 1, 1, 0, 1, 1, 0, 0, 0, 1, 1, 1, -1, 1, 0, 0, 0, 1, 0, 1};
        float[] data = new float[quads * quad.length];
        for (int i = 0; i < quads; i++) {
            System.arraycopy(quad, 0, data, i * quad.length, quad.length);
        }
        return data;
    }

    @Test
    void rejectsMissingOrMisalignedVertexPointersWithCorrectByteCount() throws Throwable {
        try (Arena arena = Arena.ofConfined()) {
            var output = arena.allocate(ADDRESS);
            assertEquals(0, (int) bindings.create.invokeExact(output));
            var handle = output.get(ADDRESS, 0);
            try {
                var mesh = arena.allocate(NativeSceneSink.MESH_SIZE, 8);
                mesh.set(JAVA_INT, 0, NativeSceneSink.MESH_SIZE);
                mesh.set(JAVA_INT, 4, 7);
                mesh.set(JAVA_INT, 8, 1);
                MemorySegment.copy(new float[]{-1, -1, 0, 1, 1, 0}, 0, mesh, JAVA_FLOAT, 16, 6);
                var data = arena.allocateFrom(JAVA_FLOAT, vertices(1));
                mesh.set(JAVA_LONG, 48, data.byteSize());
                assertEquals(1, (int) bindings.upsertRigidMesh.invokeExact(handle, mesh));
                mesh.set(ADDRESS, 40, data.asSlice(1));
                assertEquals(1, (int) bindings.upsertRigidMesh.invokeExact(handle, mesh));
                mesh.set(ADDRESS, 40, data);
                assertEquals(0, (int) bindings.upsertRigidMesh.invokeExact(handle, mesh));
            } finally {
                bindings.destroy.invokeExact(handle);
            }
        }
    }

    @Test
    void invalidReplacementsAndSpriteRectsPreserveAcceptedGeometry() {
        float[] box = {-1, -1, 0, 1, 1, 0};
        sink.upsertRigidMesh(7, 2, box, vertices(2));
        instances(1, 1);
        sink.submit(writer);
        assertThrows(IllegalStateException.class, () -> sink.upsertRigidMesh(7, 1, box, vertices(2)));
        for (int index : new int[]{24, 28, 31}) {
            float[] data = vertices(1);
            data[index] = Float.NaN;
            assertThrows(IllegalStateException.class, () -> sink.upsertRigidMesh(7, 1, box, data));
        }
        float[] zeroNormal = vertices(1);
        zeroNormal[29] = 0;
        assertThrows(IllegalStateException.class, () -> sink.upsertRigidMesh(7, 1, box, zeroNormal));
        for (float max : new float[]{0.5F, 1.5F}) {
            float[] wrong = {-1, -1, 0, max, 1, 0};
            assertThrows(IllegalStateException.class, () -> sink.upsertRigidMesh(7, 1, wrong, vertices(1)));
        }
        instances(2, 2);
        var rigid = array(writer.packet(), 432, 2L * DrawWriter.RIGID_SIZE);
        rigid.set(JAVA_FLOAT, 192 + 184, Float.NaN);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        assertEquals(1, sink.stats().accepted());
        assertEquals(2, sink.stats().quads().rigid());
        rigid.set(JAVA_FLOAT, 192 + 184, 0.25F);
        sink.submit(writer);
        assertEquals(4, sink.stats().quads().rigid());
    }

    private void instances(long frame, int count) {
        writer.begin(frame, 1, 0, ATLAS, 2);
        writer.view(new float[48], 0, 0, 0, 0, 0, 0, new float[8], 0, false);
        writer.worldProjection(new Slice(4, 16, 64));
        var draws = writer.draws();
        var model = new Surface(0, new Material(0, 1, 0.1F, 0, 36), 1, 2, 1, 0, new float[36], 0);
        var debris = new Surface(0, new Material(3, 0, 0, 0, 28), 1, 0, 2, 0, new float[36], 0);
        float[] pose = new float[16];
        pose[0] = pose[5] = pose[10] = pose[15] = 1;
        float[] box = {-1, -1, 0, 1, 1, 0};
        for (int i = 0; i < count; i++) {
            draws.rigid(7, 0, 0xFFAABBCC, 3, 4, true, pose, pose, box, new float[]{0, 1, 0, 1}, 0);
            draws.particles(new float[]{0, 0, 0, 0, 0, 0, 1, 1, 0, 1, 0, 1}, new int[]{-1, 123}, 1);
        }
        draws.instances(model, 0, Slice.EMPTY, 0, 0, DrawWriter.RIGID_INSTANCES, count, box);
        draws.instances(debris, 1, Slice.EMPTY, 0, 0, DrawWriter.PARTICLE_INSTANCES, count, box);
        writer.worldExtracted();
        writer.terrainUpload(TerrainUploadPhase.POST_WORLD);
    }

    private static SurfaceMaterial material(float roughness, float reactive) {
        return new SurfaceMaterial(Archetype.EMISSIVE, Translucency.NONE, Wind.NONE, roughness, 0, 0.04F, 2, 0, 0, 0, 0, reactive);
    }

    @Test
    void rejectsBadMaterialPointersSizesEnumsAndCounts() throws Throwable {
        try (Arena arena = Arena.ofConfined()) {
            var output = arena.allocate(ADDRESS);
            assertEquals(0, (int) bindings.create.invokeExact(output));
            var handle = output.get(ADDRESS, 0);
            try {
                var data = arena.allocate(2L * NativeSceneSink.MATERIAL_SIZE, 4);
                data.set(JAVA_INT, 0, NativeSceneSink.MATERIAL_SIZE);
                data.set(JAVA_INT, 52, NativeSceneSink.MATERIAL_SIZE);
                assertEquals(1, (int) bindings.setMaterialTable.invokeExact(handle, MemorySegment.NULL, 1));
                assertEquals(1, (int) bindings.setMaterialTable.invokeExact(handle, data, 65536));
                for (int offset : new int[]{52, 56, 60, 64, 68, 72, 76, 80, 84, 88, 92, 96, 100}) {
                    int old = data.get(JAVA_INT, offset);
                    data.set(JAVA_INT, offset, -1);
                    assertEquals(1, (int) bindings.setMaterialTable.invokeExact(handle, data, 2), "offset " + offset);
                    data.set(JAVA_INT, offset, old);
                }
                assertEquals(0, (int) bindings.setMaterialTable.invokeExact(handle, data, 2));
            } finally {
                bindings.destroy.invokeExact(handle);
            }
        }
        sink.setMaterialTable(Collections.nCopies(65535, SurfaceMaterial.DEFAULT));
        assertEquals(65535, sink.stats().materialCount());
    }

    @Test
    void copiesValidTablesAndRejectsInvalidReplacements() {
        assertEquals(76, NativeBindings.ABI_INFO_SIZE);
        assertEquals(52, NativeSceneSink.MATERIAL_SIZE);
        assertEquals(168, NativeSceneSink.STATS_SIZE);
        assertEquals(1, sink.stats().materialCount());
        sink.setMaterialTable(List.of(SurfaceMaterial.DEFAULT, material(0.5F, 1)));
        assertThrows(IllegalStateException.class, () -> sink.setMaterialTable(List.of()));
        assertThrows(IllegalStateException.class, () -> sink.setMaterialTable(List.of(material(0, 0))));
        for (float bad : new float[]{-1, 1.01F, Float.NaN, Float.POSITIVE_INFINITY}) {
            assertThrows(IllegalStateException.class, () -> sink.setMaterialTable(List.of(SurfaceMaterial.DEFAULT, material(bad, 0))));
            assertThrows(IllegalStateException.class, () -> sink.setMaterialTable(List.of(SurfaceMaterial.DEFAULT, material(0, bad))));
        }
        assertEquals(2, sink.stats().materialCount());
        sink.upsertRigidMesh(7, 1, new float[]{-1, -1, 0, 1, 1, 0}, vertices(1));
        instances(1, 2);
        var draw = array(writer.packet(), 376, DrawWriter.SEMANTIC_SIZE);
        var rigid = array(writer.packet(), 432, DrawWriter.RIGID_SIZE * 2);
        for (int id : new int[]{2, -1, 1}) {
            draw.set(JAVA_INT, 28, id);
            assertThrows(IllegalStateException.class, () -> sink.submit(writer));
            draw.set(JAVA_INT, 28, 0);
            rigid.set(JAVA_INT, DrawWriter.RIGID_SIZE + 4, id);
            assertThrows(IllegalStateException.class, () -> sink.submit(writer));
            rigid.set(JAVA_INT, DrawWriter.RIGID_SIZE + 4, 0);
        }
        int caps = draw.get(JAVA_INT, 328);
        draw.set(JAVA_INT, 328, caps & ~Capabilities.MOTION_HISTORY);
        draw.set(JAVA_INT, 8, 1);
        draw.set(JAVA_INT, 28, 1);
        rigid.set(JAVA_INT, 4, 1);
        sink.submit(writer);
        assertEquals(1, sink.stats().taggedSemanticDraws());
        assertEquals(1, sink.stats().taggedRigidInstances());
        sink.setMaterialTable(List.of(SurfaceMaterial.DEFAULT, material(1, 0)));
        draw.set(JAVA_INT, 328, caps);
        draw.set(JAVA_INT, 8, 0);
        writer.packet().set(JAVA_LONG, 8, 2);
        sink.submit(writer);
        assertEquals(2, sink.stats().accepted());
    }

    @Test
    void verifiesV12LayoutsGrowthAndMeshLifetime() {
        assertEquals(12, NativeBindings.ABI_VERSION);
        assertEquals(136, SceneFrameWriter.TERRAIN_SIZE);
        assertEquals(56, NativeSceneSink.MESH_SIZE);
        assertEquals(32, NativeSceneSink.RIGID_VERTEX_SIZE);
        assertEquals(192, DrawWriter.RIGID_SIZE);
        assertEquals(56, DrawWriter.PARTICLE_SIZE);
        assertEquals(336, DrawWriter.SEMANTIC_SIZE);
        assertEquals(488, SceneFrameWriter.FRAME_SIZE);
        assertEquals(24, SceneFrameWriter.EXTENSION_SIZE);
        assertEquals(288, SceneFrameWriter.ENVIRONMENT_SIZE);
        instances(1, 512);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        float[] box = {-1, -1, 0, 1, 1, 0};
        assertThrows(IllegalStateException.class, () -> sink.upsertRigidMesh(0, 1, box, vertices(1)));
        assertThrows(IllegalStateException.class, () -> sink.upsertRigidMesh(7, 0, box, vertices(0)));
        assertThrows(IllegalStateException.class, () -> sink.upsertRigidMesh(7, 1, new float[]{1, 0, 0, 0, 0, 0}, vertices(1)));
        assertThrows(IllegalStateException.class, () -> sink.upsertRigidMesh(7, 1, new float[]{0, 0, 0, Float.NaN, 0, 0}, vertices(1)));
        sink.upsertRigidMesh(7, 1, box, vertices(1));
        sink.upsertRigidMesh(7, 6, box, vertices(6));
        sink.submit(writer);
        assertEquals(new NativeSceneSink.QuadStats(3072, 512, 0), sink.stats().quads());
        var geometry = writer.draws().geometry();
        assertEquals(0xFFAABBCC, geometry.rigid().get(JAVA_INT, 8));
        assertEquals(1, geometry.particles().get(JAVA_FLOAT, 12));
        assertEquals(1, geometry.particles().get(JAVA_FLOAT, 28));
        assertEquals(123, geometry.particles().get(JAVA_INT, 52));
        sink.removeRigidMesh(7);
        instances(2, 1);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        assertThrows(IllegalStateException.class, () -> sink.removeRigidMesh(7));
        assertEquals(1, sink.stats().accepted());
        frame(2, 0, 0, 0);
        sink.submit(writer);
        assertEquals(new NativeSceneSink.QuadStats(0, 0, 0), sink.stats().quads());
    }

    @Test
    void validatesEnvironmentExtensionPositiveAndNegativeCases() {
        float[] id = new float[16];
        id[0] = id[5] = id[10] = id[15] = 1.0F;
        float[] sun = {0.0F, 1.0F, 0.0F};
        float[] moon = {0.0F, -1.0F, 0.0F};
        float[] sky = {0.5F, 0.7F, 1.0F};
        float[] zero3 = new float[3];
        float[] zero2 = new float[2];

        frame(1, 0, 0, 0);
        writer.environment(SceneFrameWriter.DIM_HAS_SKYLIGHT | SceneFrameWriter.DIM_OVERWORLD, sun, moon, sky, 0.0F, 6000L, 0.25F, 0.1F, SceneFrameWriter.MEDIUM_WATER, id, id, id, zero3, zero2, true);
        sink.submit(writer);
        assertEquals(1, sink.stats().accepted());
        assertEquals(0, sink.stats().errors());

        // NaN sun direction
        frame(2, 0, 0, 0);
        writer.environment(SceneFrameWriter.DIM_OVERWORLD, new float[]{Float.NaN, 1.0F, 0.0F}, moon, sky, 0.0F, 6000L, 0.0F, 0.0F, SceneFrameWriter.MEDIUM_AIR, id, id, id, zero3, zero2, false);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));

        // Non-unit sun direction
        frame(2, 0, 0, 0);
        writer.environment(SceneFrameWriter.DIM_OVERWORLD, new float[]{0.0F, 5.0F, 0.0F}, moon, sky, 0.0F, 6000L, 0.0F, 0.0F, SceneFrameWriter.MEDIUM_AIR, id, id, id, zero3, zero2, false);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));

        // Rain out of [0, 1]
        frame(2, 0, 0, 0);
        writer.environment(SceneFrameWriter.DIM_OVERWORLD, sun, moon, sky, 0.0F, 6000L, 1.5F, 0.0F, SceneFrameWriter.MEDIUM_AIR, id, id, id, zero3, zero2, false);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));

        // Invalid camera medium enum
        frame(2, 0, 0, 0);
        writer.environment(SceneFrameWriter.DIM_OVERWORLD, sun, moon, sky, 0.0F, 6000L, 0.0F, 0.0F, 99, id, id, id, zero3, zero2, false);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));

        // Duplicate extension tag
        frame(2, 0, 0, 0);
        writer.environment(SceneFrameWriter.DIM_OVERWORLD, sun, moon, sky, 0.0F, 6000L, 0.0F, 0.0F, SceneFrameWriter.MEDIUM_AIR, id, id, id, zero3, zero2, false);
        try (Arena arena = Arena.ofConfined()) {
            var extSlice = writer.packet().get(ADDRESS, 472).reinterpret(SceneFrameWriter.EXTENSION_SIZE);
            var dup = arena.allocate(2L * SceneFrameWriter.EXTENSION_SIZE, 8);
            dup.asSlice(0, SceneFrameWriter.EXTENSION_SIZE).copyFrom(extSlice);
            dup.asSlice(SceneFrameWriter.EXTENSION_SIZE, SceneFrameWriter.EXTENSION_SIZE).copyFrom(extSlice);
            writer.packet().set(ADDRESS, 472, dup);
            writer.packet().set(JAVA_INT, 480, 2);
            assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        }

        // Unknown extension tag
        frame(2, 0, 0, 0);
        writer.environment(SceneFrameWriter.DIM_OVERWORLD, sun, moon, sky, 0.0F, 6000L, 0.0F, 0.0F, SceneFrameWriter.MEDIUM_AIR, id, id, id, zero3, zero2, false);
        writer.packet().get(ADDRESS, 472).reinterpret(SceneFrameWriter.EXTENSION_SIZE).set(JAVA_INT, 0, 999);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));

        assertEquals(6, sink.stats().errors());
        assertEquals(1, sink.stats().accepted());
    }

    @Test
    void sharesTheOriginalPermutationAcrossMixedSortedRuns() {
        float[] box = {-1, -1, 0, 1, 1, 0};
        sink.upsertRigidMesh(7, 1, box, vertices(1));
        sink.registerBuffer(6, 432);
        sink.registerBuffer(8, 36);
        writer.begin(1, 1, 0, ATLAS, 2);
        writer.view(new float[48], 0, 0, 0, 0, 0, 0, new float[8], 0, false);
        writer.worldProjection(new Slice(4, 16, 64));
        var draws = writer.draws();
        var surface = new Surface(0, new Material(0, 2, 0, 0, 36), 1, 2, 1, 0, new float[36], 0);
        var vertex = new Slice(6, 0, 432);
        var sorted = new Slice(8, 0, 36);
        draws.vertices(surface, 1, vertex, sorted, 2, 0, 4);
        draws.rigid(7, 0, -1, 0, 0, false, new float[16], new float[16], box, new float[]{0, 1, 0, 1}, 0);
        draws.instances(surface, 1, sorted, 2, 4, DrawWriter.RIGID_INSTANCES, 1, box);
        draws.vertices(surface, 1, vertex, sorted, 2, 8, 4);
        writer.worldExtracted();
        writer.terrainUpload(TerrainUploadPhase.POST_WORLD);
        var stream = array(writer.packet(), 376, 3L * DrawWriter.SEMANTIC_SIZE);
        long offset = DrawWriter.SEMANTIC_SIZE + 324;
        stream.set(JAVA_INT, offset, 12);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        stream.set(JAVA_INT, offset, 4);
        sink.submit(writer);
        assertEquals(new NativeSceneSink.QuadStats(1, 0, 2), sink.stats().quads());
    }

    @Test
    void rejectsCorruptInstancesBoundsPoliciesAndRanges() {
        sink.upsertRigidMesh(7, 1, new float[]{-1, -1, 0, 1, 1, 0}, vertices(1));
        int nan = Float.floatToIntBits(Float.NaN);
        int two = Float.floatToIntBits(2);
        for (int[] field : new int[][]{{0, 448, 191}, {0, 456, 57}, {0, 448, 0}, {1, 328, -1}, {1, 328, 0}, {1, 24, 0}, {1, 288, 9}, {1, 292, 1}, {1, 296, -1}, {1, 296, 1}, {1, 300, 0}, {1, 312, nan}, {2, 0, 9}, {2, 4, 1}, {2, 20, 0}, {2, 20, 2}, {2, 24, nan}, {2, 88, nan}, {2, 152, two}, {2, 164, two}, {2, 172, nan}, {2, 176, nan}, {2, 188, nan}, {2, DrawWriter.RIGID_SIZE + 20, 0}, {3, 8, 0}, {3, 12, 0}, {3, 296, 0}, {3, 304, 0}, {3, 312, 0}, {4, 0, nan}, {4, 16, nan}, {4, 28, 0}, {4, 32, nan}, {4, 12, two}}) {
            instances(1, 2);
            var frame = writer.packet();
            var draws = array(frame, 376, 2L * DrawWriter.SEMANTIC_SIZE);
            MemorySegment target = switch (field[0]) {
                case 0 -> frame;
                case 1 -> draws;
                case 2 -> array(frame, 432, 2L * DrawWriter.RIGID_SIZE);
                case 3 -> draws.asSlice(DrawWriter.SEMANTIC_SIZE);
                default -> array(frame, 440, 2L * DrawWriter.PARTICLE_SIZE);
            };
            target.set(JAVA_INT, field[1], field[2]);
            assertThrows(IllegalStateException.class, () -> sink.submit(writer), "stream " + field[0] + " offset " + field[1]);
        }
        assertEquals(0, sink.stats().accepted());
    }

    @Test
    void keepsStableExclusiveToWorldRigidsWithCompleteHistoryAndNoGlint() {
        sink.upsertRigidMesh(7, 1, new float[]{-1, -1, 0, 1, 1, 0}, vertices(1));
        instances(1, 1);
        var model = array(writer.packet(), 376, DrawWriter.SEMANTIC_SIZE);
        model.set(JAVA_INT, 24, 16 | 2);
        model.set(JAVA_LONG, 128, 2);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        model.set(JAVA_INT, 328, model.get(JAVA_INT, 328) & ~Capabilities.MOTION_HISTORY);
        model.set(JAVA_INT, 8, 1);
        sink.submit(writer);
        assertEquals(1, sink.stats().draws().inlineGlint());

        instances(2, 1);
        writer.viewModel(new float[16]);
        model.set(JAVA_INT, 4, 3);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        model.set(JAVA_INT, 328, model.get(JAVA_INT, 328) & ~Capabilities.MOTION_HISTORY);
        model.set(JAVA_INT, 8, 2);
        sink.submit(writer);

        instances(3, 1);
        model.set(JAVA_INT, 328, model.get(JAVA_INT, 328) & ~Capabilities.MOTION_HISTORY);
        model.set(JAVA_INT, 8, 1);
        var rigid = array(writer.packet(), 432, DrawWriter.RIGID_SIZE);
        rigid.set(JAVA_INT, 20, 0);
        rigid.set(JAVA_FLOAT, 88 + 48, 1);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        rigid.set(JAVA_FLOAT, 88 + 48, 0);
        sink.submit(writer);

        draws(1);
        writer.packet().set(JAVA_LONG, 8, 4);
        var slice = array(writer.packet(), 376, DrawWriter.SEMANTIC_SIZE);
        slice.set(JAVA_INT, 24, 1);
        slice.set(JAVA_LONG, 128, 0);
        slice.set(JAVA_INT, 8, 0);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        slice.set(JAVA_INT, 8, 1);
        sink.submit(writer);
        assertEquals(1, sink.stats().quads().fallback());
    }

    @Test
    void acceptsConsecutiveUnavailableTerrainPreWorldFramesWithoutEpochReset() {
        sink.registerTexture(6);
        sink.registerTexture(7);
        var atlases = new SceneFrameWriter.Atlases(1, 6, 7, 1024, 512, 5);
        for (long frameIndex = 1; frameIndex <= 2; frameIndex++) {
            writer.begin(frameIndex, 1, 0, atlases, 2);
            writer.terrainUpload(TerrainUploadPhase.PRE_WORLD);
            writer.view(new float[48], 0, 0, 0, 0, 0, 0, new float[8], 0, false);
            writer.terrainCapabilities(Capabilities.DRAW_PASSTHROUGH, Capabilities.L1_PER_DRAW);
            writer.worldExtracted();
            assertEquals(
                Capabilities.DRAW_PASSTHROUGH | Capabilities.COMPANION_NORMAL | Capabilities.COMPANION_SPECULAR,
                writer.terrainFlags());
            assertEquals(Capabilities.L1_PER_DRAW, writer.takeoverLevel());
            sink.submit(writer);
        }
        var stats = sink.stats();
        assertEquals(2, stats.accepted());
        assertEquals(0, stats.errors());
        assertEquals(1, stats.epoch());
        assertEquals(0, stats.sections());
        assertEquals(0, stats.residentSections());
        assertEquals(3, stats.pbrAtlasFlags());
    }

    @Test
    void rejectsClosedResourcesAndPreventsPrematureUnload() {
        frame(1, 0, 0, 0);
        sink.unregister(3);
        assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        assertThrows(IllegalStateException.class, () -> sink.registerBuffer(3, 384));
        assertThrows(IllegalStateException.class, () -> sink.unregister(3));
        assertThrows(IllegalStateException.class, bindings::close);
        sink.close();
        assertThrows(IllegalStateException.class, sink::stats);
    }
}
