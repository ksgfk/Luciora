package dev.luciora.client.world;

import java.util.Arrays;

import dev.luciora.bridge.DrawWriter;
import dev.luciora.bridge.DrawWriter.Slice;
import dev.luciora.bridge.DrawWriter.Surface;
import net.minecraft.client.model.geom.ModelPart;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import org.joml.Matrix4f;
import org.joml.Matrix4fc;

/** Draw-local intervals in original vertex order. Only exact, disjoint quad runs may replace a slice. */
final class RigidBatch {
    private int[] starts = new int[16];
    private int[] ends = new int[16];
    private int[] colors = new int[16];
    private int[] overlays = new int[16];
    private int[] lights = new int[16];
    private long[] owners = new long[16];
    private ModelPart[] parts = new ModelPart[16];
    private RigidMeshes.Mesh[] meshes = new RigidMeshes.Mesh[16];
    private float[] poses = new float[16 * 16];
    private float[] uvs = new float[16 * 4];
    private int[] markStarts = new int[8];
    private int[] materials = new int[8];
    private boolean[] reactions = new boolean[8];
    private int size;
    private int marks;
    private final Matrix4f relative = new Matrix4f();
    private final Matrix4f product = new Matrix4f();
    private final float[] pose = new float[16];
    private final float[] bounds = new float[6];
    private final float[] batch = new float[6];

    void clear() {
        Arrays.fill(parts, 0, size, null);
        Arrays.fill(meshes, 0, size, null);
        size = 0;
        marks = 0;
    }

    private void grow() {
        int capacity = size * 2;
        starts = Arrays.copyOf(starts, capacity);
        ends = Arrays.copyOf(ends, capacity);
        colors = Arrays.copyOf(colors, capacity);
        overlays = Arrays.copyOf(overlays, capacity);
        lights = Arrays.copyOf(lights, capacity);
        owners = Arrays.copyOf(owners, capacity);
        parts = Arrays.copyOf(parts, capacity);
        meshes = Arrays.copyOf(meshes, capacity);
        poses = Arrays.copyOf(poses, capacity * 16);
        uvs = Arrays.copyOf(uvs, capacity * 4);
    }

    // Index zero is the implicit default material before the first transition.
    void material(int start, int id, float reactiveWeight) {
        if (start < 0 || start % 4 != 0) {
            return;
        }
        if (marks > 0 && markStarts[marks] == start) {
            marks--;
        }
        if (materials[marks] != id) {
            if (++marks == materials.length) {
                markStarts = Arrays.copyOf(markStarts, marks * 2);
                materials = Arrays.copyOf(materials, marks * 2);
                reactions = Arrays.copyOf(reactions, marks * 2);
            }
            markStarts[marks] = start;
            materials[marks] = id;
            reactions[marks] = reactiveWeight > 0;
        }
    }

    void append(int start, int end, long owner, ModelPart part, RigidMeshes.Mesh mesh, Matrix4fc matrix,
                int color, int overlay, int light, TextureAtlasSprite sprite) {
        if (start < 0 || start % 4 != 0 || end - start != mesh.quads() * 4L || !matrix.isFinite()
                || size != 0 && start < ends[size - 1]) {
            return;
        }
        if (size == parts.length) {
            grow();
        }
        starts[size] = start;
        ends[size] = end;
        owners[size] = owner;
        parts[size] = part;
        meshes[size] = mesh;
        colors[size] = color;
        overlays[size] = overlay;
        lights[size] = light;
        matrix.get(poses, size * 16);
        int uv = size * 4;
        uvs[uv] = sprite == null ? 0 : sprite.getU0();
        uvs[uv + 1] = sprite == null ? 1 : sprite.getU1();
        uvs[uv + 2] = sprite == null ? 0 : sprite.getV0();
        uvs[uv + 3] = sprite == null ? 1 : sprite.getV1();
        size++;
    }

    int emit(DrawWriter writer, Surface surface, Slice vertex, Slice index, int stride, int vertices, PoseHistory history) {
        boolean world = surface.domain() == DrawPolicy.LIT;
        int fallback = (world ? DrawPolicy.Scope.WORLD : DrawPolicy.Scope.HAND).temporal(surface.material().flags());
        if (size != 0 && ends[size - 1] > vertices) {
            writer.vertices(surface, fallback, vertex, index, stride, 0, vertices);
            return 1;
        }
        // Vanilla's part pose excludes the global model-view. The surface already contains
        // inverse(viewRotation) * dynamicModelView * translate(modelOffset).
        if (size != 0) {
            relative.set(surface.transform());
        }
        int cursor = 0;
        int packets = 0;
        int i = 0;
        int mark = 0;
        while (cursor < vertices) {
            while (mark < marks && markStarts[mark + 1] <= cursor) {
                mark++;
            }
            int limit = i < size ? starts[i] : vertices;
            if (limit > cursor) {
                if (mark < marks) {
                    limit = Math.min(limit, markStarts[mark + 1]);
                }
                writer.vertices(surface, reactions[mark] ? DrawPolicy.REACTIVE : fallback, vertex, index, stride,
                        cursor, limit - cursor, materials[mark]);
                cursor = limit;
                packets++;
                continue;
            }
            boolean stable = world && (surface.material().flags() & DrawPolicy.GLINT) == 0;
            boolean reactive = false;
            int begin = i;
            do {
                while (mark < marks && markStarts[mark + 1] <= starts[i]) {
                    mark++;
                }
                reactive |= reactions[mark];
                relative.mul(product.set(poses, i * 16), product).get(pose);
                float[] previous = world ? history.record(owners[i], parts[i], pose) : null;
                stable &= previous != null;
                Bounds.transform(meshes[i].local(), pose, bounds);
                if (i == begin) {
                    System.arraycopy(bounds, 0, batch, 0, 6);
                } else {
                    Bounds.include(batch, bounds);
                }
                writer.rigid(meshes[i].id(), materials[mark], colors[i], overlays[i], lights[i], previous != null,
                        pose, previous == null ? pose : previous, bounds, uvs, i * 4);
                cursor = ends[i++];
            } while (i < size && starts[i] == cursor);
            writer.instances(surface, reactive ? DrawPolicy.REACTIVE : stable ? DrawPolicy.STABLE : fallback, index, stride,
                    starts[begin], DrawWriter.RIGID_INSTANCES, i - begin, batch);
            packets++;
        }
        return packets;
    }
}
