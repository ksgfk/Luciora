package dev.luciora.client.terrain;

import dev.luciora.bridge.NativeFrameBuffer;
import java.lang.foreign.MemorySegment;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;
import java.util.concurrent.atomic.AtomicIntegerFieldUpdater;

/**
 * Off-heap pre-analyzed terrain mesh payload.
 * Solid quads are classified into six directional groups and one general group.
 * Cutout and translucent quads retain their source order in the upload buffer.
 */
public final class MeshPayload implements NativeFrameBuffer.PinnedPayload {
    /** Render-thread dense slot ID (1..maxSlot) assigned by TerrainResidency while staged/resident; 0 when unassigned. */
    public int slotId;
    public final long epoch;
    private volatile PinnedBytes vertices;
    public final int vertexCount;
    public final int mode;
    public static final class UploadLayout {
        public final int[] groupQuadCounts = new int[7];
        public final float[] minBounds = new float[3], maxBounds = new float[3];
        public byte[] originalQuadGroups;
    }
    private volatile UploadLayout uploadLayout;
    public UploadLayout uploadLayout() {
        return uploadLayout;
    }
    public final int layoutFlags;
    public volatile IndexSnapshot indices;

    /** The thread dropping the last pin after release owns the sole return to the pool. */
    private static final class PinnedBytes {
        private static final int RELEASED = Integer.MIN_VALUE;
        private static final AtomicIntegerFieldUpdater<PinnedBytes> STATE = AtomicIntegerFieldUpdater.newUpdater(PinnedBytes.class, "state");
        private volatile int state;
        private volatile ByteBuffer buffer;
        private MemorySegment bytes;
        private final long epoch;
        PinnedBytes(ByteBuffer buffer, int size, long epoch) {
            this.epoch = epoch;
            this.buffer = buffer;
            bytes = MemorySegment.ofBuffer(buffer).asSlice(0, size).asReadOnly();
        }
        boolean available() {
            return state >= 0;
        }
        MemorySegment pin() {
            int current;
            do {
                current = state;
                if (current < 0 || current == 0x3fff_ffff)
                    throw new IllegalStateException("Terrain upload cannot be pinned");
            } while (!STATE.compareAndSet(this, current, current + 1));
            return bytes;
        }
        boolean unpin() {
            int current;
            do {
                current = state;
                if ((current & Integer.MAX_VALUE) == 0)
                    throw new IllegalStateException("Unbalanced terrain upload pin");
            } while (!STATE.compareAndSet(this, current, current - 1));
            return current == RELEASED + 1 && recycle();
        }
        boolean release() {
            return STATE.getAndUpdate(this, value -> value | RELEASED) == 0 && recycle();
        }
        private boolean recycle() {
            var retired = buffer;
            buffer = null;
            bytes = null;
            DirectUploadPool.release(retired, epoch);
            return true;
        }
        ByteBuffer readable(int size) {
            var current = buffer;
            return current == null ? null : current.slice(0, size).asReadOnlyBuffer().order(ByteOrder.nativeOrder());
        }
    }

    public static final class IndexSnapshot implements NativeFrameBuffer.PinnedPayload {
        public final int count;
        public final int stride;
        private volatile PinnedBytes indices;
        IndexSnapshot(ByteBuffer directBuffer, int count, int stride, long epoch) {
            this.count = count;
            this.stride = stride;
            indices = new PinnedBytes(directBuffer, byteSize(), epoch);
        }
        boolean hasData() {
            return indices != null;
        }
        boolean canPin() {
            var owned = indices;
            return owned != null && owned.available();
        }
        public int byteSize() {
            return count * stride;
        }
        public ByteBuffer directBuffer() {
            var owned = indices;
            return owned == null ? null : owned.readable(byteSize());
        }
        public MemorySegment pin() {
            var owned = indices;
            if (owned == null)
                throw new IllegalStateException("Released terrain indices");
            return owned.pin();
        }
        @Override
        public void unpin() {
            var owned = indices;
            if (owned == null)
                throw new IllegalStateException("Unbalanced terrain index pin");
            if (owned.unpin())
                indices = null;
        }
        public void releaseBuffer() {
            var owned = indices;
            if (owned != null && owned.release())
                indices = null;
        }
    }

    /** Expands 26.4 section face instances and their shared baked corners for the resident vertex stream. */
    public static MeshPayload fromSection(long epoch, ByteBuffer source, int vertexCount, int faceStride, int bakedStride, int mode) {
        var packed = source.slice().order(ByteOrder.nativeOrder());
        int faces = vertexCount / 4;
        int bakedStart = Math.multiplyExact(faces, faceStride);
        if (vertexCount < 0 || vertexCount % 4 != 0 || faceStride < 24 || bakedStride % 4 != 0 || bakedStride / 4 < 20 ||
            bakedStart > packed.remaining() || (packed.remaining() - bakedStart) % bakedStride != 0)
            throw new IllegalArgumentException("Invalid packed section geometry");
        int bakedCount = (packed.remaining() - bakedStart) / bakedStride;
        var vertices = DirectUploadPool.acquire(Math.multiplyExact(vertexCount, 28), epoch);
        try {
            for (int face = 0; face < faces; ++face) {
                int offset = face * faceStride;
                int position = packed.getInt(offset);
                int color = packed.getInt(offset + 4);
                int baked = packed.getInt(offset + 20);
                if (baked < 0 || baked >= bakedCount)
                    throw new IllegalArgumentException("Baked face index outside section geometry");
                for (int corner = 0; corner < 4; ++corner) {
                    int data = bakedStart + baked * bakedStride + corner * (bakedStride / 4);
                    for (int axis = 0; axis < 3; ++axis) {
                        float origin = (((position >>> (axis * 8)) & 255) - 7) / 15.0f;
                        vertices.putFloat(origin + packed.getFloat(data + axis * 4));
                    }
                    int brightness = Byte.toUnsignedInt(packed.get(offset + 8 + corner));
                    for (int channel = 1; channel <= 3; ++channel)
                        vertices.put((byte)((((color >>> (channel * 8)) & 255) * brightness + 127) / 255));
                    vertices.put((byte)255);
                    vertices.putLong(packed.getLong(data + 12));
                    vertices.putShort((short)Byte.toUnsignedInt(packed.get(offset + 12 + 2 * corner)));
                    vertices.putShort((short)Byte.toUnsignedInt(packed.get(offset + 13 + 2 * corner)));
                }
            }
            return new MeshPayload(epoch, vertices.flip(), mode, true);
        } finally {
            DirectUploadPool.release(vertices, epoch);
        }
    }

    public MeshPayload(long epoch, ByteBuffer source) {
        this(epoch, source, 0);
    }

    public MeshPayload(long epoch, ByteBuffer source, int mode) {
        this(epoch, source, mode, mode == 1);
    }

    public MeshPayload(long epoch, ByteBuffer source, int mode, boolean canonicalBlock) {
        if (mode < 0 || mode > 2)
            throw new IllegalArgumentException("Invalid terrain material mode: " + mode);
        this.epoch = epoch;
        this.mode = mode;
        ByteBuffer data = source.slice().order(ByteOrder.nativeOrder());
        int byteSize = data.remaining();
        if (byteSize % 112 != 0)
            throw new IllegalArgumentException("Terrain mesh is not a 28-byte quad stream");
        int quadCount = byteSize / 112;
        this.vertexCount = quadCount * 4;
        if (quadCount == 0) {
            this.layoutFlags = 0;
            this.vertices = null;
            return;
        }

        var layout = new UploadLayout();
        this.uploadLayout = layout;
        var groupQuadCounts = layout.groupQuadCounts;
        var minBounds = layout.minBounds;
        var maxBounds = layout.maxBounds;
        boolean finite = true;
        boolean compact = canonicalBlock && mode <= 1;
        boolean classify = mode == 0 || (mode == 1 && canonicalBlock);
        float minX = Float.POSITIVE_INFINITY, minY = Float.POSITIVE_INFINITY, minZ = Float.POSITIVE_INFINITY;
        float maxX = Float.NEGATIVE_INFINITY, maxY = Float.NEGATIVE_INFINITY, maxZ = Float.NEGATIVE_INFINITY;

        // Keep only the packed classification. For ordered cutouts a bounded set of
        // contiguous runs can be culled without changing equal-depth coverage.
        byte[] groups = classify ? new byte[(quadCount * 3 + 7) / 8] : null;
        int cutoutRuns = 0, directionalQuads = 0, previousGroup = -1, rangeFaces = 0;
        for (int q = 0; q < quadCount; q++) {
            int base = q * 112;
            float x0 = data.getFloat(base), y0 = data.getFloat(base + 4), z0 = data.getFloat(base + 8);
            float x1 = data.getFloat(base + 28), y1 = data.getFloat(base + 32), z1 = data.getFloat(base + 36);
            float x2 = data.getFloat(base + 56), y2 = data.getFloat(base + 60), z2 = data.getFloat(base + 64);
            float x3 = data.getFloat(base + 84), y3 = data.getFloat(base + 88), z3 = data.getFloat(base + 92);

            if (compact)
                compact = exactHalf(x0) && exactHalf(y0) && exactHalf(z0) && exactHalf(x1) && exactHalf(y1) && exactHalf(z1) &&
                          exactHalf(x2) && exactHalf(y2) && exactHalf(z2) && exactHalf(x3) && exactHalf(y3) && exactHalf(z3);
            int g = 6;
            if (Float.isFinite(x0) && Float.isFinite(y0) && Float.isFinite(z0) && Float.isFinite(x1) && Float.isFinite(y1) && Float.isFinite(z1) && Float.isFinite(x2) && Float.isFinite(y2) && Float.isFinite(z2) && Float.isFinite(x3) && Float.isFinite(y3) && Float.isFinite(z3)) {
                minX = Math.min(minX, Math.min(Math.min(x0, x1), Math.min(x2, x3)));
                maxX = Math.max(maxX, Math.max(Math.max(x0, x1), Math.max(x2, x3)));
                minY = Math.min(minY, Math.min(Math.min(y0, y1), Math.min(y2, y3)));
                maxY = Math.max(maxY, Math.max(Math.max(y0, y1), Math.max(y2, y3)));
                minZ = Math.min(minZ, Math.min(Math.min(z0, z1), Math.min(z2, z3)));
                maxZ = Math.max(maxZ, Math.max(Math.max(z0, z1), Math.max(z2, z3)));
                if (classify)
                    g = classifyQuad(x0, y0, z0, x1, y1, z1, x2, y2, z2, x3, y3, z3);
            } else {
                finite = false;
            }
            if (groups != null) {
                int bit = q * 3, shift = bit & 7;
                groups[bit >>> 3] |= (byte)(g << shift);
                if (shift > 5)
                    groups[(bit >>> 3) + 1] |= (byte)(g >>> (8 - shift));
            }
            if (mode == 1) {
                if (g < 6)
                    ++directionalQuads;
                if (g != previousGroup) {
                    if (cutoutRuns < 7)
                        rangeFaces |= g << (3 * cutoutRuns);
                    ++cutoutRuns;
                    previousGroup = g;
                }
                if (cutoutRuns <= 7)
                    groupQuadCounts[cutoutRuns - 1]++;
            } else {
                groupQuadCounts[g]++;
            }
        }
        if (cutoutRuns > 7) {
            rangeFaces = longestCutoutRuns(groups, quadCount, groupQuadCounts);
            if (quadCount >= 32 && vertexCount <= 65536 && directionalQuads >= quadCount / 3)
                layout.originalQuadGroups = groups;
        }

        int nonEmptyGroups = 0;
        for (int g = 0; g < 7; g++) {
            if (groupQuadCounts[g] != 0)
                nonEmptyGroups++;
        }

        int quadBytes = compact ? 96 : 112;
        int uploadBytes = quadCount * quadBytes;
        ByteBuffer direct = DirectUploadPool.acquire(uploadBytes, epoch);
        MemorySegment srcSeg = MemorySegment.ofBuffer(data);
        MemorySegment dstSeg = MemorySegment.ofBuffer(direct);
        int[] offsets = null;
        if (mode == 0 && nonEmptyGroups > 1) {
            offsets = new int[7];
            int cursor = 0;
            for (int g = 0; g < 7; g++) {
                offsets[g] = cursor;
                cursor += groupQuadCounts[g] * quadBytes;
            }
            layout.originalQuadGroups = groups;
        }
        if (offsets == null && !compact) {
            MemorySegment.copy(srcSeg, 0L, dstSeg, 0L, byteSize);
        } else {
            for (int q = 0; q < quadCount; q++) {
                int dstOff = q * quadBytes;
                if (offsets != null) {
                    int g = groupAt(groups, q);
                    dstOff = offsets[g];
                    offsets[g] += quadBytes;
                }
                if (compact) {
                    for (int v = 0; v < 4; ++v) {
                        int src = q * 112 + v * 28, dst = dstOff + v * 24;
                        direct.putShort(dst, Float.floatToFloat16(data.getFloat(src)));
                        direct.putShort(dst + 2, Float.floatToFloat16(data.getFloat(src + 4)));
                        direct.putShort(dst + 4, Float.floatToFloat16(data.getFloat(src + 8)));
                        direct.putShort(dst + 6, (short)0x3c00);
                        direct.putLong(dst + 8, data.getLong(src + 12));
                        direct.putLong(dst + 16, data.getLong(src + 20));
                    }
                } else {
                    MemorySegment.copy(srcSeg, q * 112L, dstSeg, dstOff, 112L);
                }
            }
        }
        this.vertices = new PinnedBytes(direct, uploadBytes, epoch);
        int flags = 0;
        if (mode == 1) {
            if (nonEmptyGroups == 1 && rangeFaces == 6) {
                groupQuadCounts[0] = 0;
                groupQuadCounts[6] = quadCount;
            } else {
                flags |= NativeFrameBuffer.LAYOUT_FLAG_ORDERED_RANGES | (rangeFaces << 8);
            }
        }
        if (compact)
            flags |= NativeFrameBuffer.LAYOUT_FLAG_COMPACT_POSITION;
        if (finite) {
            minBounds[0] = minX;
            minBounds[1] = minY;
            minBounds[2] = minZ;
            maxBounds[0] = maxX;
            maxBounds[1] = maxY;
            maxBounds[2] = maxZ;
            flags |= NativeFrameBuffer.LAYOUT_FLAG_FINITE_BOUNDS;
        }
        if (layout.originalQuadGroups != null) {
            flags |= mode == 1 ? NativeFrameBuffer.LAYOUT_FLAG_CUTOUT_FACES : NativeFrameBuffer.LAYOUT_FLAG_WIREFRAME_GROUPS;
        }
        this.layoutFlags = flags;
    }

    private static int groupAt(byte[] groups, int quad) {
        int bit = quad * 3, shift = bit & 7;
        int word = Byte.toUnsignedInt(groups[bit >>> 3]);
        if (shift > 5)
            word |= Byte.toUnsignedInt(groups[(bit >>> 3) + 1]) << 8;
        return (word >>> shift) & 7;
    }

    /** At most three directional runs and four intervening full-draw ranges in original order. */
    private static int longestCutoutRuns(byte[] groups, int quads, int[] counts) {
        int[] starts = new int[3], lengths = new int[3];
        for (int start = 0; start < quads;) {
            int face = groupAt(groups, start);
            int end = start + 1;
            while (end < quads && groupAt(groups, end) == face)
                ++end;
            int length = end - start;
            if (face < 6 && length >= Math.max(8, quads / 64)) {
                int shortest = 0;
                for (int i = 1; i < lengths.length; ++i)
                    if (lengths[i] < lengths[shortest])
                        shortest = i;
                if (length > lengths[shortest]) {
                    starts[shortest] = start;
                    lengths[shortest] = length;
                }
            }
            start = end;
        }
        Arrays.fill(counts, 0);
        int faces = 0, range = 0, cursor = 0;
        for (;;) {
            int first = -1;
            for (int i = 0; i < starts.length; ++i)
                if (lengths[i] > 0 && (first < 0 || starts[i] < starts[first]))
                    first = i;
            if (first < 0)
                break;
            int start = starts[first];
            if (start > cursor) {
                faces |= 6 << (3 * range);
                counts[range++] = start - cursor;
            }
            faces |= groupAt(groups, start) << (3 * range);
            counts[range++] = lengths[first];
            cursor = start + lengths[first];
            lengths[first] = 0;
        }
        if (cursor < quads) {
            faces |= 6 << (3 * range);
            counts[range] = quads - cursor;
        }
        return faces;
    }

    private static boolean exactHalf(float value) {
        // Only normal binary16 numbers and signed zero round-trip on both GPU backends.
        int bits = Float.floatToRawIntBits(value) & Integer.MAX_VALUE;
        return bits == 0 || ((bits & 0x1fff) == 0 && bits >= 0x38800000 && bits <= 0x477fe000);
    }

    public int vertexBytes() {
        return vertexCount * ((layoutFlags & NativeFrameBuffer.LAYOUT_FLAG_COMPACT_POSITION) != 0 ? 24 : 28);
    }

    private static int classifyQuad(
        float x0, float y0, float z0,
        float x1, float y1, float z1,
        float x2, float y2, float z2,
        float x3, float y3, float z3) {
        if (x0 == x1 && x0 == x2 && x0 == x3) {
            double b1 = (double)y1 - y0, c1 = (double)z1 - z0;
            double b2 = (double)y2 - y0, c2 = (double)z2 - z0;
            double b3 = (double)y3 - y0, c3 = (double)z3 - z0;
            double n = b1 * c2 - c1 * b2;
            double m = b2 * c3 - c2 * b3;
            if (n > 0.0 && m > 0.0)
                return 0;
            if (n < 0.0 && m < 0.0)
                return 1;
        }
        if (y0 == y1 && y0 == y2 && y0 == y3) {
            double b1 = (double)z1 - z0, c1 = (double)x1 - x0;
            double b2 = (double)z2 - z0, c2 = (double)x2 - x0;
            double b3 = (double)z3 - z0, c3 = (double)x3 - x0;
            double n = b1 * c2 - c1 * b2;
            double m = b2 * c3 - c2 * b3;
            if (n > 0.0 && m > 0.0)
                return 2;
            if (n < 0.0 && m < 0.0)
                return 3;
        }
        if (z0 == z1 && z0 == z2 && z0 == z3) {
            double b1 = (double)x1 - x0, c1 = (double)y1 - y0;
            double b2 = (double)x2 - x0, c2 = (double)y2 - y0;
            double b3 = (double)x3 - x0, c3 = (double)y3 - y0;
            double n = b1 * c2 - c1 * b2;
            double m = b2 * c3 - c2 * b3;
            if (n > 0.0 && m > 0.0)
                return 4;
            if (n < 0.0 && m < 0.0)
                return 5;
        }
        return 6;
    }

    public ByteBuffer directVertices() {
        var owned = vertices;
        return owned == null ? null : owned.readable(vertexBytes());
    }
    public boolean hasVertices() {
        return vertices != null;
    }
    public MemorySegment pin() {
        var owned = vertices;
        if (owned == null)
            throw new IllegalStateException("Empty terrain mesh");
        return owned.pin();
    }
    @Override
    public void unpin() {
        var owned = vertices;
        if (owned == null)
            throw new IllegalStateException("Unbalanced terrain vertex pin");
        if (owned.unpin()) {
            uploadLayout = null;
            vertices = null;
        }
    }
    public void releaseVertices() {
        var owned = vertices;
        if (owned != null && owned.release()) {
            uploadLayout = null;
            vertices = null;
        }
    }

    /** Render-thread upload callbacks publish the newest sort. Recorded commands own their own pins. */
    public void replaceIndices(IndexSnapshot next) {
        var previous = indices;
        indices = next;
        if (previous != null && previous != next)
            previous.releaseBuffer();
    }

    public IndexSnapshot copyIndices(ByteBuffer source, int stride) {
        ByteBuffer data = source.slice().order(ByteOrder.nativeOrder());
        int count = vertexCount / 4 * 6;
        if ((stride != 2 && stride != 4) || data.remaining() != count * stride)
            throw new IllegalArgumentException("Invalid transparent indices");
        int size = data.remaining();
        for (int i = 0; i < count; i++) {
            int value = stride == 2 ? Short.toUnsignedInt(data.getShort(i * 2)) : data.getInt(i * 4);
            if (value < 0 || value >= vertexCount)
                throw new IllegalArgumentException("Transparent index outside mesh");
        }
        ByteBuffer direct = DirectUploadPool.acquire(size, epoch);
        try {
            MemorySegment.copy(MemorySegment.ofBuffer(data), 0, MemorySegment.ofBuffer(direct), 0, size);
            return new IndexSnapshot(direct, count, stride, epoch);
        } catch (RuntimeException | Error failure) {
            DirectUploadPool.release(direct, epoch);
            throw failure;
        }
    }
}
