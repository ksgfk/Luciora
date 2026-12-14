package dev.luciora.client.terrain;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertTrue;

import dev.luciora.bridge.NativeFrameBuffer;
import java.lang.foreign.ValueLayout;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.BitSet;
import java.util.List;
import org.junit.jupiter.api.AfterEach;
import org.junit.jupiter.api.Test;
class TerrainCaptureTest {
    @AfterEach
    void cleanup() {
        TerrainCapture.activate(false);
    }
    private static SectionPayload mesh() {
        return new SectionPayload(TerrainCapture.epoch(), new MeshPayload(TerrainCapture.epoch(), ByteBuffer.allocate(112)));
    }
    @Test
    void cutoutCoverageAndCompanionsAccumulateAcrossTheWholeMesh() {
        int base = NativeFrameBuffer.LAYOUT_FLAG_INTRINSIC;
        int filters = NativeFrameBuffer.LAYOUT_FLAG_HAS_FILTERS;
        int blockers = NativeFrameBuffer.LAYOUT_FLAG_HAS_BLOCKERS;
        for (int id : new int[] {16, 17, 24, 25})
            assertEquals(base | filters, TerrainMaterials.includeMaterial(base, id | 2048, false));
        assertEquals(base | blockers, TerrainMaterials.includeMaterial(base, 8, false));
        int mixed = TerrainMaterials.includeMaterial(base | filters, 5 | 1 << 16, false);
        assertEquals(filters | blockers, mixed);
        assertEquals(mixed, TerrainMaterials.includeMaterial(mixed, 17, false));
        assertEquals(filters, TerrainMaterials.includeMaterial(base, 16 | 1 << 17, false));
        for (int id : new int[]{1, 10, 12, 12 | 256, 13, 23})
            assertEquals(base | filters, TerrainMaterials.includeMaterial(base, id, true));
        int dark = TerrainMaterials.includeMaterial(base, 12 | 512 | 2048, true);
        assertEquals(base | blockers, dark);
        assertEquals(filters | blockers, TerrainMaterials.includeMaterial(dark, 1 | 1 << 16, true));
    }

    @Test
    void preservesTwoSectionFacesSharingOneBakedQuad() {
        int faceBytes = 32, quadBytes = 128;
        var packed = ByteBuffer.allocateDirect(2 * faceBytes + quadBytes).order(ByteOrder.nativeOrder());
        for (int face = 0; face < 2; ++face) {
            int at = face * faceBytes;
            packed.putInt(at, (7 + face * 15) | (22 << 8) | (37 << 16));
            packed.put(at + 5, (byte)255).put(at + 6, (byte)127).put(at + 7, (byte)0);
            for (int corner = 0; corner < 4; ++corner) {
                packed.put(at + 8 + corner, (byte)128);
                packed.putShort(at + 12 + 2 * corner, (short)0xe010);
            }
        }
        for (int corner = 0; corner < 4; ++corner) {
            int at = 2 * faceBytes + corner * (quadBytes / 4);
            packed.putFloat(at, corner & 1).putFloat(at + 4, corner >>> 1).putFloat(at + 8, 0.5f);
            packed.putFloat(at + 12, 0.125f * corner).putFloat(at + 16, 1.0f);
        }
        var mesh = MeshPayload.fromSection(TerrainCapture.epoch(), packed, 8, faceBytes, quadBytes, 2, NativeFrameBuffer.LAYOUT_FLAG_INTRINSIC);
        try {
            assertTrue((mesh.layoutFlags & NativeFrameBuffer.LAYOUT_FLAG_INTRINSIC) != 0);
            assertEquals(packed, mesh.directVertices());
            assertEquals(192, mesh.vertexBytes());
            assertEquals(0, mesh.uploadLayout().minBounds[0]);
            assertEquals(2, mesh.uploadLayout().maxBounds[0]);
            assertEquals(2.5f, mesh.uploadLayout().maxBounds[2]);
        } finally {
            mesh.releaseVertices();
        }
    }

    @Test
    void retiringWorldIgnoresLateWorkersAndReleasesLayoutAfterLastPin() {
        TerrainCapture.activate(true);
        var old = mesh();
        var layer = old.layers[0];
        var first = layer.pin();
        var second = layer.pin();
        TerrainCapture.invalidate();
        var fresh = mesh();
        fresh.layers[0].releaseVertices();
        long idle = DirectUploadPool.pooledBytes();
        assertTrue(idle > 0);
        layer.releaseVertices();
        layer.unpin();
        assertNotNull(layer.uploadLayout());
        assertEquals(first.get(ValueLayout.JAVA_BYTE, 0), second.get(ValueLayout.JAVA_BYTE, 0));
        layer.unpin();
        assertNull(layer.uploadLayout());
        assertEquals(4, layer.vertexCount);
        var late = new MeshPayload(old.epoch, ByteBuffer.allocate(112));
        late.releaseVertices();
        TerrainCapture.removed(old);
        TerrainCapture.recordDirtyIndices(old);
        var events = new ArrayList<SectionPayload>();
        TerrainCapture.drainRemoved(events);
        TerrainCapture.drainDirtyIndices(events);
        assertTrue(events.isEmpty());
        assertEquals(idle, DirectUploadPool.pooledBytes());
    }
    @Test
    void largeSectionReusesEightMiBBucket() {
        DirectUploadPool.clearForTests();
        var buffer = DirectUploadPool.acquire((4 << 20) + 1);
        assertEquals(8 << 20, buffer.capacity());
        DirectUploadPool.release(buffer);
        assertSame(buffer, DirectUploadPool.acquire(8 << 20));
    }
    @Test
    void idlePoolTrimsBuffersReturnedAfterTheFirstIdlePeriod() {
        TerrainCapture.invalidate();
        var first = DirectUploadPool.acquire(8 << 20);
        long beforeBorrow = System.nanoTime();
        var late = DirectUploadPool.acquire(8 << 20);
        DirectUploadPool.release(first);
        DirectUploadPool.trimIdle(beforeBorrow);
        assertEquals(8 << 20, DirectUploadPool.pooledBytes());
        long quiet = System.nanoTime() + 3_000_000_000L;
        DirectUploadPool.trimIdle(quiet);
        assertEquals(0, DirectUploadPool.pooledBytes());
        DirectUploadPool.release(late);
        DirectUploadPool.trimIdle(quiet + 3_000_000_000L);
        assertEquals(0, DirectUploadPool.pooledBytes());
    }
    @Test
    void refreshesMoreThan64DirtySlotsWithoutFullCapture() throws Exception {
        TerrainCapture.activate(true);
        var field = TerrainCapture.class.getDeclaredField("buffer");
        field.setAccessible(true);
        var buffer = (TerrainCapture.Buffer)field.get(null);
        for (int i = 0; i < 128; i++) {
            var payload = mesh();
            buffer.put(i, payload, i, 0, 0, 0, 1, 0);
            TerrainCapture.recordDirtyIndices(payload);
        }
        buffer.finish(128);
        assertTrue(TerrainCapture.refreshDirty(TerrainCapture.epoch()));
        assertEquals(128, buffer.uploadCandidates.size());
    }
    @Test
    void casterShellsCoverTheCubeOnceAndRespectEveryIntegerRadius() {
        int radius = 14;
        int[] order = ShadowSections.orderedOffsets(radius);
        assertEquals(29 * 29 * 29, order.length);
        var seen = new BitSet();
        int prior = -1;
        for (int offset : order) {
            int xyz = offset;
            assertFalse(seen.get(xyz));
            seen.set(xyz);
            int x = (xyz & 63) - radius, y = ((xyz >> 6) & 63) - radius, z = (xyz >> 12) - radius;
            assertTrue(Math.max(Math.abs(x), Math.max(Math.abs(y), Math.abs(z))) <= radius);
            int shell = (int)Math.ceil(Math.sqrt(x * x + y * y + z * z));
            assertTrue(shell >= prior);
            prior = shell;
        }
    }

    @Test
    void casterUnionCoversTheLightFacingDepthAtEveryAxis() {
        int[] offsets = ShadowSections.reachableOffsets();
        var seen = new BitSet();
        int last = -1;
        for (int value : offsets) {
            assertFalse(seen.get(value));
            seen.set(value);
            int x = (value & 63) - 21;
            int y = ((value >> 6) & 63) - 21;
            int z = (value >> 12) - 21;
            int shell = (int)Math.ceil(Math.sqrt(x * x + y * y + z * z));
            assertTrue(shell >= last);
            last = shell;
        }
        for (int z = -21; z <= 21; z++) {
            for (int y = -21; y <= 21; y++) {
                for (int x = -21; x <= 21; x++) {
                    int value = (x + 21) | (y + 21) << 6 | (z + 21) << 12;
                    assertEquals(ShadowSections.inShadowRange(x, y, z), seen.get(value));
                    if (x * x + y * y + z * z <= 400) assertTrue(seen.get(value));
                }
            }
        }
        assertTrue(ShadowSections.inShadowRange(0, 15, -6));
        assertTrue(ShadowSections.inShadowRange(-21, 0, 0));
        assertFalse(ShadowSections.inShadowRange(21, 21, 0));
        assertFalse(ShadowSections.inShadowRange(0, 0, 22));
    }

    @Test
    void offscreenPublicationsInvalidateOnlyTheAffectedCandidateSet() {
        var index = new ShadowSections.CasterIndex(120000);
        var current = new BitSet();
        index.reset();
        index.bind(99999, 0, true);
        index.bind(0, 25875, false);
        index.bind(256, 31012, true);
        assertEquals(2, index.snapshot(current));
        assertFalse(index.changed());
        index.publish(99999, true);
        index.publish(119999, true);
        assertFalse(index.changed());
        index.publish(99999, false);
        index.publish(0, true);
        assertTrue(index.changed());
        assertEquals(0, current.nextSetBit(0));
        assertEquals(31012, current.nextSetBit(1));
        assertEquals(2, index.snapshot(current));
        assertEquals(25875, current.nextSetBit(0));
        assertEquals(31012, current.nextSetBit(25876));
        index.reset();
        index.bind(256, 3, true);
        index.bind(99999, 1, false);
        assertEquals(1, index.snapshot(current));
        index.publish(0, false);
        assertFalse(index.changed());
        index.publish(99999, true);
        assertTrue(index.changed());
        assertEquals(2, index.snapshot(current));
        assertEquals(1, current.nextSetBit(0));
        assertEquals(3, current.nextSetBit(2));
        assertEquals(-1, current.nextSetBit(4));
    }

    @Test
    void sparseCasterCapturesKeepTheirReservationUntilShadowsAreReleased() {
        var buffer = new TerrainCapture.Buffer();
        buffer.ensureCapacity(23000);
        buffer.casterCapacity = 23000;
        for (int i = 0; i < 240; i++) buffer.trimIdle();
        assertEquals(32768, buffer.payloads.length);
        buffer.clear();
        for (int i = 0; i < 120; i++) buffer.trimIdle();
        assertEquals(1024, buffer.payloads.length);
    }

    @Test
    void largeCandidateSetDeduplicatesAfterGrowthAndGenerationWrap() {
        var buffer = new TerrainCapture.Buffer();
        buffer.ensureCapacity(2048);
        for (int pass = 0; pass < 2; pass++)
            for (int slot = 1024; slot < 1280; slot++)
                buffer.addCandidate(slot);
        assertEquals(256, buffer.uploadCandidates.size());
        buffer.generation = -1;
        buffer.resetCandidates();
        buffer.addCandidate(1024);
        assertArrayEquals(new int[] {1024}, buffer.uploadCandidates.toIntArray());
    }
    @Test
    void shrinkingAndGrowingCaptureReleasesDiscardedPayloads() {
        var buffer = new TerrainCapture.Buffer();
        var a = mesh();
        var b = mesh();
        buffer.put(0, a, 0, 0, 0, 0, 1, 0);
        buffer.put(1024, b, 0, 0, 0, 0, 1, 0);
        buffer.finish(1025);
        assertTrue(buffer.payloads.length >= 1025);
        buffer.finish(1);
        assertSame(a, buffer.payloads[0]);
        for (int i = 1; i < buffer.payloads.length; i++)
            assertNull(buffer.payloads[i]);
        buffer.clear();
        assertNull(buffer.payloads[0]);
        assertEquals(0, buffer.count);
    }
    @Test
    void sortedIndexUpdatesOnlyMarkTheCurrentOccupantOfACapturedSlot() {
        var buffer = new TerrainCapture.Buffer();
        var old = mesh();
        var current = mesh();
        buffer.put(0, old, 0, 0, 0, 0, 1, 0);
        buffer.finish(1);
        buffer.put(0, current, 0, 0, 0, 0, 1, 0);
        buffer.refreshIndexCandidate(old);
        assertTrue(buffer.uploadCandidates.isEmpty());
        buffer.refreshIndexCandidate(current);
        buffer.refreshIndexCandidate(current);
        assertArrayEquals(new int[] {0}, buffer.uploadCandidates.toIntArray());
        buffer.finish(0);
        assertFalse(buffer.contains(current));
    }
    @Test
    void frameResetInvalidationAndDeactivationReleaseSnapshotAndReferences() throws Exception {
        var field = TerrainCapture.class.getDeclaredField("buffer");
        field.setAccessible(true);
        var snapshotFlag = TerrainCapture.class.getDeclaredField("hasSnapshot");
        snapshotFlag.setAccessible(true);
        var capturedFlag = TerrainCapture.class.getDeclaredField("capturedSinceBeginFrame");
        capturedFlag.setAccessible(true);
        var buffer = (TerrainCapture.Buffer)field.get(null);
        for (int operation = 0; operation < 3; operation++) {
            buffer = (TerrainCapture.Buffer)field.get(null);
            TerrainCapture.activate(true);
            var payload = mesh();
            buffer.put(0, payload, 0, 0, 0, 0, 1, 0);
            buffer.finish(1);
            snapshotFlag.setBoolean(null, true);
            capturedFlag.setBoolean(null, false);
            TerrainCapture.removed(payload);
            if (operation == 0)
                TerrainCapture.beginFrame();
            else if (operation == 1)
                TerrainCapture.invalidate();
            else
                TerrainCapture.activate(false);
            assertNull(TerrainCapture.snapshot());
            assertEquals(0, buffer.count);
            assertNull(buffer.payloads[0]);
            var removed = new ArrayList<SectionPayload>(operation == 0 ? 1 : 0);
            TerrainCapture.drainRemoved(removed);
            if (operation == 0)
                assertEquals(List.of(payload), removed);
            else
                assertTrue(removed.isEmpty());
        }
        // Consecutive active frame keeps warm snapshot buffer across one beginFrame(), then clears if no capture runs.
        TerrainCapture.activate(true);
        buffer = (TerrainCapture.Buffer)field.get(null);
        var activePayload = mesh();
        buffer.put(0, activePayload, 0, 0, 0, 0, 1, 0);
        buffer.finish(1);
        snapshotFlag.setBoolean(null, true);
        capturedFlag.setBoolean(null, true);
        TerrainCapture.beginFrame();
        assertNull(TerrainCapture.snapshot());
        assertEquals(1, buffer.count);
        assertSame(activePayload, buffer.payloads[0]);
        // Second beginFrame without a capture in between releases warm references.
        TerrainCapture.beginFrame();
        assertEquals(0, buffer.count);
        assertNull(buffer.payloads[0]);
    }
    @Test
    void dirtyIndicesQueueDrainsAndClearsOnInvalidate() {
        TerrainCapture.activate(true);
        var payload = mesh();
        TerrainCapture.recordDirtyIndices(payload);
        var drained = new ArrayList<SectionPayload>(1);
        TerrainCapture.drainDirtyIndices(drained);
        assertEquals(List.of(payload), drained);
        TerrainCapture.recordDirtyIndices(payload);
        TerrainCapture.invalidate();
        drained.clear();
        TerrainCapture.drainDirtyIndices(drained);
        assertTrue(drained.isEmpty());
    }
    @Test
    void distanceKeysAreNonnegativeAndMonotone() {
        int last = -1;
        for (double distance : new double[] {0, .001, 1, 16, 1e6, 1e16, Double.POSITIVE_INFINITY, Double.NaN}) {
            int key = TerrainCapture.distanceKey(distance);
            assertTrue(key >= 0);
            assertTrue(key >= last);
            last = key;
        }
    }
    @Test
    void noopTerrainStagingBufferSkipsCopiesAndNeverFills() {
        try (var staging = new NoopTerrainStagingBuffer()) {
            var data = ByteBuffer.allocate(256);
            var first = staging.tryAppend(data);
            var second = staging.tryAppend(data);
            assertNotNull(first);
            assertSame(first, second);
            assertEquals(256, first.size());
            assertEquals(100, staging.tryAppend(data.slice(42, 100)).size());
            assertEquals(256, first.size());
            assertEquals(0, data.position());
            first.close();
            try (var uploader = staging.startUploading(null)) {
                uploader.checkValidFor(staging);
            }
        }
    }
    @Test
    void relativeMillisecondsPreserveUnsignedPrecisionAndReserveZero() {
        assertEquals(0, TerrainCapture.encodeFadeStartMs(0));
        assertEquals(1, TerrainCapture.encodeRelativeMillis(-1));
        assertEquals(1, TerrainCapture.encodeRelativeMillis(0));
        assertEquals(16_777_218, TerrainCapture.encodeRelativeMillis(16_777_217));
        assertEquals(0x8000_0000, TerrainCapture.encodeRelativeMillis(0x7fff_ffffL));
        assertEquals(0xffff_fffe, TerrainCapture.encodeRelativeMillis(0xffff_fffdL));
        assertEquals(0, TerrainCapture.encodeRelativeMillis(0xffff_fffeL));
        assertEquals(0, TerrainCapture.encodeRelativeMillis(0x1_0000_0000L));
    }
}
