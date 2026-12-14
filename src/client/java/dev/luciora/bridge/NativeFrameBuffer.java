package dev.luciora.bridge;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import it.unimi.dsi.fastutil.objects.ObjectArrayList;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.util.Arrays;

/** Render-thread scratch storage. Reserve all capacities before writing; pointers expire on growth or close. */
public final class NativeFrameBuffer implements AutoCloseable {
    @FunctionalInterface
    public interface PinnedPayload {
        void unpin();
    }
    static final class Storage implements AutoCloseable {
        private Arena arena;
        private int lowUsageFrames;
        MemorySegment segment = MemorySegment.NULL;
        void reserve(long bytes) {
            if (segment.byteSize() > 16L * 1024 * 1024 && bytes < segment.byteSize() / 4) {
                if (++lowUsageFrames == 120)
                    close();
            } else {
                lowUsageFrames = 0;
            }
            reserve(bytes, false);
        }
        void reserve(long bytes, boolean preserve) {
            if (bytes <= segment.byteSize())
                return;
            long capacity = 8;
            while (capacity < bytes)
                capacity = Math.multiplyExact(capacity, 2);
            var next = Arena.ofConfined();
            MemorySegment replacement;
            try {
                replacement = next.allocate(capacity, 8);
            } catch (RuntimeException | Error failure) {
                next.close();
                throw failure;
            }
            if (preserve && segment.byteSize() != 0)
                MemorySegment.copy(segment, 0, replacement, 0, segment.byteSize());
            close();
            arena = next;
            segment = replacement;
        }
        @Override
        public void close() {
            lowUsageFrames = 0;
            if (arena != null) {
                arena.close();
                arena = null;
                segment = MemorySegment.NULL;
            }
        }
    }
    private final Arena fixed = Arena.ofConfined();
    private MemorySegment descriptor;
    private long visibleVersion, originVersion, instancesVersion, instanceBaseVersion;
    private int instanceCapacity;
    private final Storage[] arrays = new Storage[5];
    private final Storage instanceSlots = new Storage();
    private boolean useInstancePool;
    private boolean hasDrawIds;
    private final Storage layouts = new Storage();
    private final Storage upload = new Storage();
    private final int[] counts = new int[5];
    private final ObjectArrayList<Object> borrowed = new ObjectArrayList<>();
    private Arena externalCopies;
    private final ObjectArrayList<PinnedPayload> pinnedMeshes = new ObjectArrayList<>();
    private final ObjectArrayList<PinnedPayload> pinnedIndices = new ObjectArrayList<>();
    private int layoutCount;
    private long uploadCursor;
    private boolean closed;

    public static final int BYTE_SIZE = 328;
    public static final int MESH_UPDATE_STRIDE = 32;
    public static final int MESH_LAYOUT_STRIDE = 72;
    public static final int LAYOUT_FLAG_FINITE_BOUNDS = 1;
    public static final int LAYOUT_FLAG_WIREFRAME_GROUPS = 2;
    public static final int LAYOUT_FLAG_ORDERED_RANGES = 4;
    public static final int LAYOUT_FLAG_COMPACT_POSITION = 8;
    public static final int LAYOUT_FLAG_CUTOUT_FACES = 16;
    public static final int LAYOUT_FLAG_PACKED = 32;
    public static final int LAYOUT_FLAG_HAS_FILTERS = 64;
    public static final int LAYOUT_FLAG_HAS_BLOCKERS = 128;
    public static final int LAYOUT_FLAG_INTRINSIC = 1 << 29;

    private final boolean pooledTerrain;
    public NativeFrameBuffer() {
        this(false);
    }
    public NativeFrameBuffer(boolean pooledTerrain) {
        this.pooledTerrain = pooledTerrain;
        for (int i = 0; i < arrays.length; i++)
            arrays[i] = new Storage();
    }
    private static int capacity(ObjectArrayList<?> list) {
        return list.elements().length;
    }
    private static void reservePins(ObjectArrayList<?> pins, int count) {
        int current = capacity(pins);
        if (count > current)
            pins.ensureCapacity(Math.max(count, current + (current >>> 1)));
    }
    public boolean fitsIdlePool(long maxBytes, int maxReferences) {
        long bytes = (descriptor == null ? 0 : descriptor.byteSize()) + instanceSlots.segment.byteSize() + layouts.segment.byteSize() + upload.segment.byteSize();
        for (var array : arrays)
            bytes += array.segment.byteSize();
        return bytes <= maxBytes && (long)capacity(borrowed) + capacity(pinnedMeshes) + capacity(pinnedIndices) <= maxReferences;
    }
    public boolean isTerrainStorage() {
        return pooledTerrain;
    }
    public boolean isClosed() {
        return closed;
    }

    public void begin(int visibleCapacity, int removedCapacity, int meshCapacity, int indexCapacity, long uploadBytes) {
        begin(visibleCapacity, visibleCapacity, removedCapacity, meshCapacity, indexCapacity, uploadBytes);
    }
    public void begin(int visibleCapacity, int instanceCapacity, int removedCapacity, int meshCapacity, int indexCapacity, long uploadBytes) {
        if (closed)
            throw new IllegalStateException("Frame buffer is closed");
        clearBorrowed();
        if (pooledTerrain) {
            reservePins(pinnedMeshes, meshCapacity);
            reservePins(pinnedIndices, indexCapacity);
        }
        arrays[0].reserve(24L * indexCapacity);
        arrays[1].reserve((long)MESH_UPDATE_STRIDE * meshCapacity);
        arrays[2].reserve(8L * Math.max(256, removedCapacity));
        arrays[3].reserve(32L * Math.max(1024, visibleCapacity));
        arrays[4].reserve(16L * Math.max(1024, instanceCapacity));
        layouts.reserve((long)MESH_LAYOUT_STRIDE * meshCapacity);
        upload.reserve(uploadBytes);
        useInstancePool = false;
        hasDrawIds = false;
        Arrays.fill(counts, 0);
        layoutCount = 0;
        uploadCursor = 0;
        visibleVersion = originVersion = instancesVersion = instanceBaseVersion = 0;
        this.instanceCapacity = 0;
    }
    public void retainBorrowed(Object owner) {
        if (owner != null)
            borrowed.add(owner);
    }
    public void clearBorrowed() {
        for (int i = 0; i < pinnedMeshes.size(); i++)
            pinnedMeshes.get(i).unpin();
        for (int i = 0; i < pinnedIndices.size(); i++)
            pinnedIndices.get(i).unpin();
        pinnedMeshes.clear();
        pinnedIndices.clear();
        borrowed.clear();
        if (externalCopies != null) {
            externalCopies.close();
            externalCopies = null;
        }
    }
    public void versions(long visible, long origins, long instances) {
        visibleVersion = visible;
        originVersion = origins;
        instancesVersion = instances;
    }
    private long dataOffset(long bytes) {
        long offset = (uploadCursor + 7) & ~7L;
        uploadCursor = Math.addExact(offset, bytes);
        if (uploadCursor > upload.segment.byteSize())
            throw new IllegalStateException("Upload capacity was not reserved");
        return offset;
    }
    public static long alignedBytes(long bytes) {
        return Math.addExact(bytes, 7) & ~7L;
    }
    private void indexHeader(long id, MemorySegment pointer, int count, int stride) {
        var s = arrays[0].segment;
        long o = counts[0]++ * 24L;
        s.set(JAVA_LONG, o, id);
        s.set(ADDRESS, o + 8, pointer);
        s.set(JAVA_INT, o + 16, count);
        s.set(JAVA_INT, o + 20, stride);
    }
    private MemorySegment own(MemorySegment source, long bytes) {
        if (externalCopies == null)
            externalCopies = Arena.ofConfined();
        var copy = externalCopies.allocate(bytes, 8);
        MemorySegment.copy(source, 0, copy, 0, bytes);
        return copy;
    }
    public void indexPooled(long id, MemorySegment nativeIndices, int count, PinnedPayload owner) {
        indexPooled(id, nativeIndices, count, 4, owner);
    }
    public void indexPooled(long id, MemorySegment nativeIndices, int count, int stride, PinnedPayload owner) {
        pinnedIndices.add(owner);
        indexHeader(id, nativeIndices, count, stride);
    }
    public void meshPooled(long id, MemorySegment nativeVertices, int vertexCount, int layer,
                           int[] groupQuadCounts, int layoutFlags, float[] minBounds, float[] maxBounds, byte[] wireframeGroups,
                           PinnedPayload owner) {
        pinnedMeshes.add(owner);
        meshRecord(id, nativeVertices, vertexCount, layer, groupQuadCounts, layoutFlags, minBounds, maxBounds, wireframeGroups);
    }
    public void indexDirect(long id, MemorySegment nativeIndices, int count, Object owner) {
        long bytes = count * 4L;
        if (nativeIndices == null || !nativeIndices.isNative() || nativeIndices.byteSize() < bytes)
            throw new IllegalArgumentException("Direct terrain indices must be a native segment covering count*4 bytes");
        indexHeader(id, own(nativeIndices, bytes), count, 4);
    }
    public void meshDirect(long id, MemorySegment nativeVertices, int vertexCount, int layer, Object owner,
                           int[] groupQuadCounts, int layoutFlags, float[] minBounds, float[] maxBounds, byte[] wireframeGroups) {
        long bytes = (layoutFlags & LAYOUT_FLAG_PACKED) != 0 ? nativeVertices.byteSize() : vertexCount * ((layoutFlags & LAYOUT_FLAG_COMPACT_POSITION) != 0 ? 24L : 28L);
        if (nativeVertices == null || !nativeVertices.isNative() || nativeVertices.byteSize() < bytes)
            throw new IllegalArgumentException("Direct terrain vertex storage is smaller than the mesh layout requires");
        meshRecord(id, own(nativeVertices, bytes), vertexCount, layer, groupQuadCounts, layoutFlags, minBounds, maxBounds, wireframeGroups);
    }
    private void meshRecord(long id, MemorySegment nativeVertices, int vertexCount, int layer,
                            int[] groupQuadCounts, int layoutFlags, float[] minBounds, float[] maxBounds, byte[] wireframeGroups) {
        if (groupQuadCounts == null || groupQuadCounts.length != 7 || minBounds == null || minBounds.length != 3 || maxBounds == null || maxBounds.length != 3)
            throw new IllegalArgumentException("Invalid preanalyzed terrain layout arrays");
        MemorySegment wfPtr = MemorySegment.NULL;
        int wfLen = 0;
        if (wireframeGroups != null && wireframeGroups.length > 0) {
            long wfOffset = dataOffset(wireframeGroups.length);
            MemorySegment.copy(MemorySegment.ofArray(wireframeGroups), 0, upload.segment, wfOffset, wireframeGroups.length);
            wfPtr = upload.segment.asSlice(wfOffset, wireframeGroups.length);
            wfLen = wireframeGroups.length;
        }
        var ls = layouts.segment;
        long lo = layoutCount++ * (long)MESH_LAYOUT_STRIDE;
        for (int g = 0; g < 7; g++)
            ls.set(JAVA_INT, lo + g * 4L, groupQuadCounts[g]);
        ls.set(JAVA_INT, lo + 28, layoutFlags);
        for (int a = 0; a < 3; a++) {
            ls.set(JAVA_FLOAT, lo + 32 + a * 4L, minBounds[a]);
            ls.set(JAVA_FLOAT, lo + 44 + a * 4L, maxBounds[a]);
        }
        ls.set(ADDRESS, lo + 56, wfPtr);
        ls.set(JAVA_INT, lo + 64, wfLen);
        ls.set(JAVA_INT, lo + 68, (layoutFlags & LAYOUT_FLAG_PACKED) != 0 ? Math.toIntExact(nativeVertices.byteSize()) : 0);

        var s = arrays[1].segment;
        long o = counts[1]++ * (long)MESH_UPDATE_STRIDE;
        s.set(JAVA_LONG, o, id);
        s.set(ADDRESS, o + 8, nativeVertices);
        s.set(JAVA_INT, o + 16, vertexCount);
        s.set(JAVA_INT, o + 20, layer);
        s.set(JAVA_LONG, o + 24, ls.address() + lo);
    }
    public void visible(long mesh, int elementMask, int sortKey, int firstInstance, int instanceCount) {
        var s = arrays[3].segment;
        long o = counts[3]++ * 24L;
        s.set(JAVA_LONG, o, mesh);
        s.set(JAVA_INT, o + 8, elementMask);
        s.set(JAVA_INT, o + 12, sortKey);
        s.set(JAVA_INT, o + 16, firstInstance);
        s.set(JAVA_INT, o + 20, instanceCount);
    }
    public void instancePool(int capacity, long baseVersion, int maxUpdates) {
        useInstancePool = true;
        instanceSlots.reserve(maxUpdates * 4L);
        instanceCapacity = capacity;
        instanceBaseVersion = baseVersion;
    }
    public void updateInstance(int slot, int x, int y, int z, int fadeStartMs) {
        int index = instance(x, y, z, fadeStartMs);
        instanceSlots.segment.setAtIndex(JAVA_INT, index, slot);
    }
    public int instance(int x, int y, int z, int fadeStartMs) {
        int index = counts[4]++;
        var s = arrays[4].segment;
        long o = index * 16L;
        s.set(JAVA_INT, o, x);
        s.set(JAVA_INT, o + 4, y);
        s.set(JAVA_INT, o + 8, z);
        s.set(JAVA_INT, o + 12, fadeStartMs);
        return index;
    }
    private void removed(int array, long id) {
        arrays[array].segment.set(JAVA_LONG, counts[array]++ * 8L, id);
    }
    public void removeMesh(long id) {
        removed(2, id);
    }
    public MemorySegment visibleSegment() {
        return arrays[3].segment;
    }
    public MemorySegment instanceSegment() {
        return arrays[4].segment;
    }
    public void setVisibleAndInstanceCounts(int visibleCount, int instanceCount) {
        if (visibleCount < 0 || visibleCount * 24L > arrays[3].segment.byteSize() ||
            instanceCount < 0 || instanceCount * 16L > arrays[4].segment.byteSize()) {
            throw new IllegalArgumentException("Visible or instance count exceeds reserved capacity");
        }
        counts[3] = visibleCount;
        counts[4] = instanceCount;
    }
    public void setVisibleCount(int count) {
        setVisibleAndInstanceCounts(count, counts[4]);
    }
    public int visibleCount() {
        return counts[3];
    }
    public void setVisibleDrawIds(int[] baseAndInstance) {
        int count = visibleCount();
        if (baseAndInstance.length < 2L * count || 32L * count > arrays[3].segment.byteSize())
            throw new IllegalArgumentException("Incomplete terrain draw IDs");
        MemorySegment.copy(baseAndInstance, 0, arrays[3].segment, JAVA_INT, count * 24L, count * 2);
        hasDrawIds = true;
    }
    private static void floats(MemorySegment target, long offset, float[] values, int count) {
        if (values.length != count)
            throw new IllegalArgumentException("Expected " + count + " floats");
        for (int i = 0; i < count; i++)
            target.set(JAVA_FLOAT, offset + i * 4L, values[i]);
    }
    public MemorySegment finish(NativeRenderer.Frame frame) {
        if (descriptor == null)
            descriptor = fixed.allocate(BYTE_SIZE, 8);
        writeDescriptor(frame, descriptor);
        return descriptor;
    }
    public void writeDescriptor(NativeRenderer.Frame frame, MemorySegment s) {
        s.set(JAVA_LONG, 272, visibleVersion);
        s.set(JAVA_LONG, 280, originVersion);
        s.set(JAVA_LONG, 288, instancesVersion);
        s.set(JAVA_INT, 304, instanceCapacity);
        s.set(JAVA_INT, 308, 0);
        s.set(JAVA_LONG, 312, instanceBaseVersion);
        s.set(JAVA_INT, 0, BYTE_SIZE);
        s.set(JAVA_INT, 4, frame.flags | (useInstancePool ? NativeRenderer.INSTANCE_POOL : 0) | (hasDrawIds ? 16384 : 0));
        s.set(ADDRESS, 296, useInstancePool && counts[4] != 0 ? instanceSlots.segment : MemorySegment.NULL);
        s.set(JAVA_LONG, 8, frame.epoch);
        s.set(JAVA_LONG, 16, frame.outputSequence);
        for (int i = 0; i < 5; i++) {
            s.set(ADDRESS, 24 + i * 8L, counts[i] == 0 ? MemorySegment.NULL : arrays[i].segment);
            s.set(JAVA_INT, 64 + i * 4L, counts[i]);
        }
        s.set(JAVA_INT, 320, frame.fadeNowMs);
        s.set(JAVA_INT, 324, frame.fadeDurationMs);
        floats(s, 84, frame.projection, 16);
        floats(s, 148, frame.view, 16);
        for (int i = 0; i < 3; i++)
            s.set(JAVA_INT, 212 + i * 4L, frame.cameraBlock[i]);
        floats(s, 224, frame.cameraFraction, 3);
        floats(s, 236, frame.fogColor, 4);
        floats(s, 252, frame.fogDistances, 4);
    }
    @Override
    public void close() {
        if (closed)
            return;
        clearBorrowed();
        for (var storage : arrays)
            storage.close();
        instanceSlots.close();
        layouts.close();
        upload.close();
        fixed.close();
        closed = true;
    }
}
