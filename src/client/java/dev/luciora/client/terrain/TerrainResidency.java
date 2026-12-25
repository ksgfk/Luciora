package dev.luciora.client.terrain;

import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.bridge.SceneFrameWriter.Atlases;

import java.util.Arrays;
import java.util.concurrent.ConcurrentLinkedQueue;

/**
 * IDs are local to one world. Only the render thread allocates, reuses or publishes them.
 */
public final class TerrainResidency {
    public static final TerrainResidency WORLD = new TerrainResidency();

    private record Release(long epoch, int id) {
    }

    private final ConcurrentLinkedQueue<Release> pending = new ConcurrentLinkedQueue<>();
    private volatile Thread owner;
    private long epoch = 1;
    private int next;
    private int[] free = new int[256];
    private int[] removed = new int[256];
    private int available;
    private int removals;

    public void reset() {
        epoch++;
        next = 0;
        available = 0;
        removals = 0;
    }

    public long epoch() {
        return epoch;
    }

    public void begin(SceneFrameWriter writer, long frame, int capacity, Atlases atlas, long lightmap) {
        owner = Thread.currentThread();
        for (Release release; (release = pending.poll()) != null; ) {
            release(release.epoch(), release.id());
        }
        writer.begin(frame, epoch, capacity, atlas, lightmap, removed, removals);
        removals = 0;
    }

    public int acquire() {
        return available == 0 ? ++next : free[--available];
    }

    public void release(long generation, int id) {
        if (id == 0) {
            return;
        }
        // The vanilla dispatcher may retire a mesh on a worker under its allocation lock.
        if (Thread.currentThread() != owner) {
            pending.add(new Release(generation, id));
        } else if (epoch == generation) {
            if (available == free.length) {
                free = Arrays.copyOf(free, available * 2);
            }
            if (removals == removed.length) {
                removed = Arrays.copyOf(removed, removals * 2);
            }
            removed[removals++] = id;
            free[available++] = id;
        }
    }
}
