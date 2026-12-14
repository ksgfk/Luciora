package dev.luciora.client.world;

import dev.luciora.bridge.NativeRenderer;
import it.unimi.dsi.fastutil.objects.Object2IntOpenHashMap;
import java.lang.foreign.MemorySegment;
import java.lang.ref.WeakReference;
import java.util.Arrays;
import java.util.IdentityHashMap;
import net.minecraft.client.renderer.texture.UvMapping;
import net.minecraft.client.resources.palette.PalettedTextureManager;
import net.minecraft.world.phys.Vec3;
import org.joml.Matrix4fc;

/** Render-thread pose history. Indices are attached before mesh sorting, never inferred from draw order. */
public final class PartMotion {
    public interface HandSink {
        void position(int entity, boolean left, Matrix4fc pose);
    }

    public interface EntityOwner {
        int luciora$ownerId();
        void luciora$setOwnerId(int id);
    }

    // Entity keys are Integer, block-position keys Long. The two namespaces cannot alias.
    // The retained ModelPart itself survives reordering. Its numeric mesh ID
    // may be recycled after a resource reload.
    private record Key(Object subject, Object shape, int material) {}
    private record Equipped(Object subject, int base, int trim) {}
    private static final int WORDS = NativeRenderer.WORLD_PART_BYTES / Integer.BYTES;
    private static final int TRANSFORM = 12;
    private static PartMotion current;
    private final WeakReference<Object> world;
    private final IdentityHashMap<Object, Object> submissions = new IdentityHashMap<>();
    private Poses last = new Poses();
    private Poses next = new Poses();
    private Vec3 eye;
    private Vec3 translation;
    private int[] records = new int[256 * WORDS];
    private int count;
    private Object[] stack = new Object[8];
    private int depth;
    private Object subject;
    private UvMapping mapping;
    private Equipped equipped;
    private int material;
    private boolean temporal;
    private HandSink hands;

    private PartMotion(Object world) {
        this.world = new WeakReference<>(world);
    }

    public static void frame(Object world, boolean temporal, HandSink hands, Vec3 eye) {
        if (world == null) {
            current = null;
            return;
        }
        if (current == null || current.world.get() != world) current = new PartMotion(world);
        current.temporal = temporal;
        current.hands = hands;
        current.advance(eye);
    }

    private void advance(Vec3 position) {
        var table = last;
        last = next;
        next = table;
        next.heads.clear();
        translation = eye == null ? Vec3.ZERO : position.subtract(eye);
        eye = position;
        submissions.clear();
        depth = 0;
        subject = null;
        mapping = null;
        equipped = null;
        material = 0;
        count = 0;
    }

    public static boolean active() {
        return current != null;
    }

    public static void push(Object owner) {
        var history = current;
        if (history == null) return;
        if (history.depth == history.stack.length) history.stack = Arrays.copyOf(history.stack, history.depth * 2);
        history.stack[history.depth++] = history.subject;
        history.subject = owner;
    }

    public static void pop() {
        var history = current;
        if (history == null || history.depth == 0) return;
        history.subject = history.stack[--history.depth];
        history.stack[history.depth] = null;
    }

    public static void itemPosition(boolean left, Matrix4fc pose) {
        var history = current;
        if (history != null && history.hands != null && history.subject instanceof Integer entity)
            history.hands.position(entity, left, pose);
    }

    public static void equipment(String asset, String trim) {
        if (current != null) current.equipped = new Equipped(current.subject, category(asset), category(trim));
    }

    public static void endEquipment() {
        if (current != null) current.equipped = null;
    }

    // Matches the surface categories shared with terrain. The trim palette is independent of the armor asset.
    static int category(String material) {
        return switch (material.substring(material.lastIndexOf('/') + 1)) {
            case "chainmail", "iron" -> 3;
            case "gold" -> 4;
            case "copper" -> 5;
            case "diamond", "emerald", "lapis" -> 6;
            case "quartz" -> 8;
            case "resin" -> 9;
            case "amethyst" -> 11;
            case "leather", "wolf" -> 14;
            case "netherite" -> 21;
            case "redstone" -> 22;
            default -> 0;
        };
    }

    public static void submit(Object submission) {
        if (current == null) return;
        if (current.equipped != null) current.submissions.put(submission, current.equipped);
        else if (current.temporal && current.subject != null) current.submissions.put(submission, current.subject);
    }

    public static void prepare(Object submission, UvMapping mapping) {
        if (current == null) return;
        Object source = current.submissions.get(submission);
        if (source instanceof Equipped equipped) {
            current.subject = equipped.subject();
            current.material = mapping instanceof PalettedTextureManager.Handle ? equipped.trim() : equipped.base();
        } else {
            current.subject = source;
            current.material = 0;
        }
        current.mapping = mapping;
    }

    public static void finish() {
        if (current == null) return;
        current.subject = null;
        current.mapping = null;
        current.material = 0;
        current.equipped = null;
        current.submissions.clear();
        current.hands = null;
    }

    static void capture(int[] instance, int offset, Object shape) {
        if (current != null) current.append(instance, offset, shape);
    }

    private void append(int[] instance, int offset, Object shape) {
        // The last eight bytes are zeroed by RetainedModelManager. Without TAA only
        // mapped UVs need a table lookup, while material tags travel in the instance.
        instance[offset + 19] = material << 2;
        if (!temporal && mapping == null) return;
        if (count * WORDS == records.length) records = Arrays.copyOf(records, Math.multiplyExact(records.length, 2));
        int base = count * WORDS;
        int index = 0;
        if (temporal && subject != null) {
            var key = new Key(subject, shape, material);
            index = last.take(key, instance, offset, translation);
            next.add(key, instance, offset, count);
        }
        if (index != 0) System.arraycopy(last.rows, (index - 1) * TRANSFORM, records, base, TRANSFORM);
        else System.arraycopy(instance, offset, records, base, TRANSFORM);
        float u = mapping == null ? 0 : mapping.getU(0);
        float v = mapping == null ? 0 : mapping.getV(0);
        records[base + 12] = Float.floatToRawIntBits(u);
        records[base + 13] = Float.floatToRawIntBits(v);
        records[base + 14] = Float.floatToRawIntBits(mapping == null ? 1 : mapping.getU(1) - u);
        records[base + 15] = Float.floatToRawIntBits(mapping == null ? 1 : mapping.getV(1) - v);
        instance[offset + 18] = ++count;
        instance[offset + 19] |= (index == 0 ? 0 : 1) | (mapping == null ? 0 : 2);
    }

    private static final class Poses {
        private final Object2IntOpenHashMap<Key> heads = new Object2IntOpenHashMap<>();
        private int[] links = new int[256];
        private int[] rows = new int[256 * TRANSFORM];

        void add(Key key, int[] instance, int offset, int slot) {
            if (slot >= links.length) {
                int length = Math.max(slot + 1, Math.multiplyExact(2, links.length));
                links = Arrays.copyOf(links, length);
                rows = Arrays.copyOf(rows, Math.multiplyExact(length, TRANSFORM));
            }
            links[slot] = heads.put(key, slot + 1);
            System.arraycopy(instance, offset, rows, slot * TRANSFORM, TRANSFORM);
        }

        // Each preceding pose is consumed at most once. Unique parts need no
        // distance calculation or extra hash lookup. A repeated shape such as
        // a dragon segment is associated with its closest remaining transform.
        int take(Key key, int[] instance, int offset, Vec3 translation) {
            int head = heads.getInt(key);
            if (head == 0 || links[head - 1] < 0) return 0;
            if (links[head - 1] == 0) {
                links[head - 1] = -1;
                return head;
            }
            int best = head, before = 0, previous = 0;
            double minimum = Double.POSITIVE_INFINITY;
            for (int at = head; at != 0; at = links[at - 1]) {
                double cost = distance((at - 1) * TRANSFORM, instance, offset, translation);
                if (cost < minimum) {
                    best = at;
                    before = previous;
                    minimum = cost;
                }
                previous = at;
            }
            if (before == 0) heads.put(key, links[best - 1]);
            else links[before - 1] = links[best - 1];
            return best;
        }

        // Mean squared displacement of the transformed unit cube centred
        // at the part origin. The per-axis second moment is 1/12.
        private double distance(int base, int[] instance, int offset, Vec3 translation) {
            double cost = 0;
            for (int row = 0; row < 3; ++row) {
                double delta = row == 0 ? translation.x : row == 1 ? translation.y : translation.z;
                int a = base + row * 4, b = offset + row * 4;
                delta += (double)Float.intBitsToFloat(instance[b + 3]) - Float.intBitsToFloat(rows[a + 3]);
                cost += delta * delta;
                for (int i = 0; i < 3; ++i) {
                    double change = (double)Float.intBitsToFloat(instance[b + i]) - Float.intBitsToFloat(rows[a + i]);
                    cost += change * change / 12;
                }
            }
            return cost;
        }
    }

    public static MemorySegment snapshot() {
        if (current == null || current.count == 0) return MemorySegment.NULL;
        return MemorySegment.ofArray(current.records).asSlice(0, (long)current.count * NativeRenderer.WORLD_PART_BYTES).asReadOnly();
    }
}
