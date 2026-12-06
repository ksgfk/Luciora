package dev.luciora.client.terrain;

import com.mojang.blaze3d.vertex.TlsfAllocator;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.Map;

/** Tracks the vertex offsets observed by Minecraft multidraw without allocating a second GPU mesh pool. */
public final class TerrainVertexAddresses<T> {
    private static final class Heap extends TlsfAllocator.Heap {
        final TlsfAllocator allocator;
        Heap(int size) {
            super(size);
            allocator = new TlsfAllocator(this);
        }
    }
    private final int heapSize, stride;
    private final ArrayList<Heap> heaps = new ArrayList<>();
    private final Map<T, TlsfAllocator.Allocation> allocations = new HashMap<>();
    private boolean grew;

    public TerrainVertexAddresses(int heapSize, int stride) {
        this.heapSize = heapSize;
        this.stride = stride;
    }

    public int allocate(T key, long bytes) {
        TlsfAllocator.Allocation allocation = null;
        for (var heap : heaps) {
            allocation = heap.allocator.allocate(bytes, stride);
            if (allocation != null)
                break;
        }
        if (allocation == null) {
            var heap = new Heap(heapSize);
            heaps.add(heap);
            grew = true;
            allocation = heap.allocator.allocate(bytes, stride);
        }
        if (allocation == null)
            return -1;
        allocations.put(key, allocation);
        return Math.toIntExact(allocation.getOffsetFromHeap() / stride);
    }

    public void remove(T key) {
        var allocation = allocations.remove(key);
        if (allocation != null)
            ((Heap)allocation.getHeap()).allocator.free(allocation);
    }

    public boolean finishDrain() {
        boolean changed = grew;
        grew = false;
        for (var it = heaps.iterator(); it.hasNext();) {
            if (it.next().allocator.isCompletelyFree()) {
                it.remove();
                return true;
            }
        }
        return changed;
    }
}
