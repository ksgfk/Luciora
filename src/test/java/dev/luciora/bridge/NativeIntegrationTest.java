package dev.luciora.bridge;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.io.IOException;
import java.lang.foreign.MemorySegment;

import dev.luciora.bridge.DrawWriter.Command;
import dev.luciora.bridge.DrawWriter.Material;
import dev.luciora.bridge.DrawWriter.Raster;
import dev.luciora.bridge.DrawWriter.Slice;
import org.junit.jupiter.api.AfterEach;
import org.junit.jupiter.api.BeforeEach;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.Test;

@Tag("native")
final class NativeIntegrationTest {
    private static final int TERRAIN = SceneFrameWriter.FRAME_SIZE;
    private static final int SECTION = TERRAIN + 40;
    private static final int SOLID = SECTION + 56;
    private static final int TRANSLUCENT = SOLID + 128;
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
        writer.begin(index, 3, 1, 1, 2);
        writer.view(new float[48], x, y, z, 0.5F, 0.5F, 0.5F, new float[8], 0.75F, true);
        writer.section(-16, 32, 0, 1000, new float[]{0, 0, 0, 16, 1, 16});
        writer.layer(0, 3, 32, 352, 0, 0, 0, 7, 42, new int[]{0, 1, 1, 1, 2, 1, 3, 1, 4, 1, 5, 1, 6, 1});
        writer.layer(2, 4, 0, 160, 5, 8, 12, 1, 6, new int[]{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1});
        writer.worldExtracted();
        writer.postWorldUpload();
    }

    @Test
    void roundTripsMultipleHeapsAndCameraMasks() {
        frame(1, 1, 31, 17);
        long address = writer.packet().address();
        sink.submit(writer);
        assertEquals(new NativeSceneSink.Stats(1, 1, 3, 1, 0, 8, 7, 3, 3, 0b1011001, 1, 1, NativeSceneSink.DrawStats.EMPTY), sink.stats());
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
        int[] offsets = {0, 4, 24, 28, 32, TERRAIN, TERRAIN + 4, SECTION, SECTION + 48, SOLID,
                SOLID + 56, SOLID + 60, SOLID + 64, SOLID + 68, SOLID + 80, SOLID + 124};
        for (int offset : offsets) {
            frame(2, 0, 0, 0);
            writer.packet().set(JAVA_INT, offset, 0);
            assertThrows(IllegalStateException.class, () -> sink.submit(writer), "offset " + offset);
        }
        assertEquals(1, sink.stats().frame());
        assertEquals(offsets.length + 1, sink.stats().errors());
        frame(2, 0, 0, 0);
        sink.submit(writer);
        assertEquals(3, sink.stats().heaps());
    }

    @Test
    void rejectsOutOfBoundsOverflowAndWrongResourceKinds() {
        for (long[] change : new long[][]{{SOLID + 16, 48}, {SOLID + 16, -16}, {SOLID + 8, 2},
                {TRANSLUCENT + 40, 10}, {TRANSLUCENT + 48, 11}, {TRANSLUCENT + 32, 0},
                {TERRAIN + 8, 3}, {TERRAIN + 16, 0}, {TERRAIN + 32, 439}}) {
            frame(1, 0, 0, 0);
            writer.packet().set(JAVA_LONG, change[0], change[1]);
            assertThrows(IllegalStateException.class, () -> sink.submit(writer));
        }
        assertEquals(0, sink.stats().accepted());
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
        assertEquals(8, sink.stats().errors());
    }

    @Test
    void growsTheStreamAndCountsSharedHeapsOnce() {
        writer.begin(1, 4, 80, 1, 2);
        writer.view(new float[48], 0, 0, 0, 0, 0, 0, new float[8], 0, false);
        sink.registerBuffer(6, 80 * 160);
        for (int i = 0; i < 80; i++) {
            writer.section(i * 16, 0, 0, 1, new float[]{0, 0, 0, 16, 16, 16});
            writer.layer(1, 6, i * 160L, 160, 0, 0, 0, 1, 6, new int[]{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1});
        }
        assertThrows(IllegalStateException.class, () -> writer.section(0, 0, 0, 0, new float[6]));
        writer.worldExtracted();
        writer.postWorldUpload();
        sink.submit(writer);
        assertEquals(1, sink.stats().heaps());
        assertEquals(80, sink.stats().sections());
        assertEquals(80, sink.stats().faces());
        writer.begin(2, 5, 0, 1, 2);
        writer.view(new float[48], 0, 0, 0, 0, 0, 0, new float[8], 0, false);
        writer.worldExtracted();
        writer.postWorldUpload();
        sink.submit(writer);
        assertEquals(0, sink.stats().heaps());
        assertEquals(0, sink.stats().sections());
    }

    private void draws(int pairs) {
        writer.begin(1, 1, 0, 1, 2);
        writer.view(new float[48], 0, 0, 0, 0, 0, 0, new float[8], 0, true);
        writer.viewModel(new float[16]);
        Slice projection = new Slice(4, 16, 64);
        writer.worldProjection(projection);
        var draws = writer.draws();
        for (int i = 0; i < pairs; i++) {
            draws.semantic(0, 1, new Material(0, 1, 0.1F, 3, 36), new Slice(3, 0, 144),
                    new Slice(5, 8, 12), 2, 4, new Command(true, 6, 1, 0, 0, 0, 1),
                    1, 2, 1, 2, new float[36], 0.75F);
            draws.opaque(1, 1, new Raster(20, true, false, 3, true, 1), 1,
                    new Command(true, 0, 0, 0, 0, 0, 1), new int[]{0, 0, 512, 256, 1, 1, 25, 25},
                    new Slice(3, 0, 12), 2, new Slice(5, 0, 20), new byte[]{7, 2, 1});
            draws.vertex(1, new Slice(3, 16, 128));
            draws.binding(0, 0, 0, new Slice(4, 0, 64), 0);
            draws.binding(0, 1, 2, projection, 0);
            draws.binding(2, 2, 3, new Slice(2, 0, 0), 8);
            draws.binding(0, 3, 4, projection, 0);
            draws.endOpaque(0b1010);
        }
        writer.worldExtracted();
        writer.postWorldUpload();
    }

    @Test
    void acceptsHandAndCustomInputAttachmentsOnlyWithTheirRequiredState() {
        writer.begin(1, 1, 0, 1, 2);
        writer.view(new float[48], 0, 0, 0, 0, 0, 0, new float[8], 0, true);
        writer.worldProjection(new Slice(4, 16, 64));
        var draws = writer.draws();
        draws.semantic(3, 2, new Material(0, 1, 0.1F, 4, 36), new Slice(3, 0, 144),
                Slice.EMPTY, 0, 4, new Command(true, 6, 1, 0, 0, 0, 1),
                1, 0, 0, 2, new float[36], 0);
        for (int stage = 1; stage <= 3; stage++) {
            draws.opaque(1, 1, new Raster(40 + stage, true, false, 3, false, 2), stage,
                    new Command(false, 3, 1, 0, 0, 0, 1), new int[]{1, 2, 300, 400, 0, 0, 0, 0},
                    Slice.EMPTY, 0, Slice.EMPTY, null);
            draws.binding(3, 0, 0, new Slice(2, 0, 0), 0);
            draws.endOpaque(0);
        }
        writer.worldExtracted();
        writer.postWorldUpload();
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
        for (int[] field : new int[][]{{0, 392}, {0, 400}, {1, 0}, {1, 48}, {1, 72}, {2, 0}, {2, 152},
                {2, 320}, {2, 344}, {2, 368}, {3, 0}, {3, 32}}) {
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
        for (int[] field : new int[][]{{0, 312, 0x7fc00000}, {1, 4, 4}, {1, 8, 0}, {1, 136, 0x7fc00000},
                {1, 216, 0x7fc00000}, {1, 104, 5}, {1, 80, 16}, {2, 76, 0}, {2, 4, 0}, {2, 8, 0}, {2, 364, 0b1011},
                {2, 364, 0b0010}, {2, 36, 2}}) {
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
