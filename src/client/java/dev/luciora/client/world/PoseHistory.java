package dev.luciora.client.world;

import java.util.ArrayList;
import java.util.Arrays;

import net.minecraft.client.model.geom.ModelPart;

/**
 * Exactly two rendered generations. A ModelPart has reference identity, even across shared model submissions.
 */
final class PoseHistory {
    record Camera(int x, int y, int z, double dx, double dy, double dz) {
    }

    private static final class Entry {
        private final float[] pose = new float[16];
        private int next;
        private int tail;
    }

    private static final class Frame {
        private final ArrayList<Entry> slots = new ArrayList<>();
        private long[] owners = new long[128];
        private ModelPart[] parts = new ModelPart[128];
        private int[] headIndices = new int[128];
        private int[] occupied = new int[64];
        private int keys;
        private int used;

        private int find(long owner, ModelPart part) {
            int mask = owners.length - 1;
            int hash = Long.hashCode(owner) * 0x9E3779B9 ^ System.identityHashCode(part);
            int slot = (hash ^ hash >>> 16) & mask;
            while (owners[slot] != 0 && (owners[slot] != owner || parts[slot] != part)) {
                slot = (slot + 1) & mask;
            }
            return slot;
        }

        private void grow() {
            var oldOwners = owners;
            var oldParts = parts;
            var oldHeads = headIndices;
            owners = new long[oldOwners.length * 2];
            parts = new ModelPart[owners.length];
            headIndices = new int[owners.length];
            occupied = Arrays.copyOf(occupied, owners.length / 2);
            for (int i = 0; i < keys; i++) {
                int old = occupied[i];
                int slot = find(oldOwners[old], oldParts[old]);
                owners[slot] = oldOwners[old];
                parts[slot] = oldParts[old];
                headIndices[slot] = oldHeads[old];
                occupied[i] = slot;
            }
        }

        void append(long owner, ModelPart part, float[] pose) {
            if (keys == occupied.length) {
                grow();
            }
            if (used == slots.size()) {
                slots.add(new Entry());
            }
            int index = used++;
            Entry entry = slots.get(index);
            System.arraycopy(pose, 0, entry.pose, 0, 16);
            entry.next = -1;
            entry.tail = index;
            int slot = find(owner, part);
            if (owners[slot] == 0) {
                occupied[keys++] = slot;
                owners[slot] = owner;
                parts[slot] = part;
                headIndices[slot] = index;
            } else {
                var head = slots.get(headIndices[slot]);
                slots.get(head.tail).next = index;
                head.tail = index;
            }
        }

        Entry take(long owner, ModelPart part) {
            int slot = find(owner, part);
            if (owners[slot] == 0 || headIndices[slot] < 0) {
                return null;
            }
            Entry old = slots.get(headIndices[slot]);
            headIndices[slot] = old.next;
            return old;
        }

        void retire() {
            while (keys != 0) {
                int slot = occupied[--keys];
                owners[slot] = 0;
                parts[slot] = null;
            }
            used = 0;
        }
    }

    private Frame previous = new Frame();
    private Frame current = new Frame();
    private Camera camera;
    private double dx;
    private double dy;
    private double dz;

    void begin(Camera next) {
        if (camera != null) {
            dx = ((double) camera.x - next.x) + (camera.dx - next.dx);
            dy = ((double) camera.y - next.y) + (camera.dy - next.dy);
            dz = ((double) camera.z - next.z) + (camera.dz - next.dz);
        }
        camera = next;
    }

    /**
     * Consume at most one previous occurrence in draw order. The result is borrowed until end().
     */
    float[] record(long owner, ModelPart part, float[] pose) {
        if (owner == 0) {
            return null;
        }
        current.append(owner, part, pose);
        Entry old = previous.take(owner, part);
        if (old == null) {
            return null;
        }
        float[] matrix = old.pose;
        double x = matrix[12] + dx;
        double y = matrix[13] + dy;
        double z = matrix[14] + dz;
        if (square(x - pose[12]) + square(y - pose[13]) + square(z - pose[14]) > 16 * 16) {
            return null;
        }
        matrix[12] = (float) x;
        matrix[13] = (float) y;
        matrix[14] = (float) z;
        return matrix;
    }

    private static double square(double value) {
        return value * value;
    }

    void end() {
        previous.retire();
        Frame retired = previous;
        previous = current;
        current = retired;
    }

    void reset() {
        previous.retire();
        current.retire();
        camera = null;
    }
}
