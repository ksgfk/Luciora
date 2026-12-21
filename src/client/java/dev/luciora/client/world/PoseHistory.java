package dev.luciora.client.world;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.Map;

import net.minecraft.client.model.geom.ModelPart;

/** Exactly two rendered generations. A ModelPart has reference identity, even across shared model submissions. */
final class PoseHistory {
    record Camera(int x, int y, int z, double dx, double dy, double dz) {
    }

    private record Key(long owner, ModelPart part) {
    }

    private static final class Entry {
        private final float[] pose = new float[16];
        private Entry next;
        private Entry tail;
    }

    private static final class Frame {
        private final ArrayList<Entry> slots = new ArrayList<>();
        private Map<Key, Entry> heads = new HashMap<>();
        private int used;

        void append(Key key, float[] pose) {
            if (used == slots.size()) {
                slots.add(new Entry());
            }
            Entry entry = slots.get(used++);
            System.arraycopy(pose, 0, entry.pose, 0, 16);
            entry.next = null;
            entry.tail = entry;
            Entry first = heads.putIfAbsent(key, entry);
            if (first != null) {
                first.tail.next = entry;
                first.tail = entry;
            }
        }

        Entry take(Key key) {
            Entry old = heads.get(key);
            if (old != null) {
                heads.put(key, old.next);
            }
            return old;
        }

        // Retire all model references in O(1). Only numeric poses and links within the pool survive.
        void retire() {
            heads = HashMap.newHashMap(used);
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

    /** Consume at most one previous occurrence in draw order. The result is borrowed until end(). */
    float[] record(long owner, ModelPart part, float[] pose) {
        if (owner == 0) {
            return null;
        }
        Key key = new Key(owner, part);
        current.append(key, pose);
        Entry old = previous.take(key);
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
        previous = new Frame();
        current = new Frame();
        camera = null;
    }
}
