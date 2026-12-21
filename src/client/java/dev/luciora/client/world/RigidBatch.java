package dev.luciora.client.world;

import java.util.ArrayList;

import dev.luciora.bridge.DrawWriter;
import dev.luciora.bridge.DrawWriter.Slice;
import dev.luciora.bridge.DrawWriter.Surface;
import dev.luciora.bridge.DrawWriter.UvRect;
import net.minecraft.client.model.geom.ModelPart;
import org.joml.Matrix4f;
import org.joml.Matrix4fc;

/** Draw-local intervals in original vertex order. Only exact, disjoint quad runs may replace a slice. */
final class RigidBatch {
    private record Part(int start, int end, long owner, ModelPart part, RigidMeshes.Mesh mesh, Matrix4f pose,
                        int color, int overlay, int light, UvRect uv) {
    }

    private record Mark(int start, int material, boolean reactive) {
    }

    private static final Mark DEFAULT = new Mark(0, 0, false);
    private final ArrayList<Part> parts = new ArrayList<>();
    private final ArrayList<Mark> marks = new ArrayList<>();

    // A shared atlas draw can switch material at each submit without switching the vanilla builder.
    void material(int start, int id, float reactiveWeight) {
        if (start < 0 || start % 4 != 0) {
            return;
        }
        if (!marks.isEmpty() && marks.getLast().start == start) {
            marks.removeLast();
        }
        if ((marks.isEmpty() ? 0 : marks.getLast().material) != id) {
            marks.add(new Mark(start, id, reactiveWeight > 0));
        }
    }

    void append(int start, int end, long owner, ModelPart part, RigidMeshes.Mesh mesh, Matrix4fc pose,
                int color, int overlay, int light, UvRect uv) {
        if (start < 0 || start % 4 != 0 || end - start != mesh.quads() * 4L || !pose.isFinite()
                || !parts.isEmpty() && start < parts.getLast().end) {
            return;
        }
        parts.add(new Part(start, end, owner, part, mesh, new Matrix4f(pose), color, overlay, light, uv));
    }

    int emit(DrawWriter writer, Surface surface, Slice vertex, Slice index, int stride, int vertices, PoseHistory history) {
        boolean world = surface.domain() == DrawPolicy.LIT;
        int fallback = (world ? DrawPolicy.Scope.WORLD : DrawPolicy.Scope.HAND).temporal(surface.material().flags());
        if (!parts.isEmpty() && parts.getLast().end > vertices) {
            writer.vertices(surface, fallback, vertex, index, stride, 0, vertices);
            return 1;
        }
        // Vanilla's part pose excludes the global model-view. The surface already contains
        // inverse(viewRotation) * dynamicModelView * translate(modelOffset).
        Matrix4f relative = parts.isEmpty() ? null : new Matrix4f().set(surface.transform());
        Matrix4f product = parts.isEmpty() ? null : new Matrix4f();
        float[] pose = parts.isEmpty() ? null : new float[16];
        float[] bounds = parts.isEmpty() ? null : new float[6];
        int cursor = 0;
        int packets = 0;
        int i = 0;
        int next = 0;
        Mark mark = DEFAULT;
        while (cursor < vertices) {
            while (next < marks.size() && marks.get(next).start <= cursor) {
                mark = marks.get(next++);
            }
            int limit = i < parts.size() ? parts.get(i).start : vertices;
            if (limit > cursor) {
                if (next < marks.size()) {
                    limit = Math.min(limit, marks.get(next).start);
                }
                writer.vertices(surface, mark.reactive ? DrawPolicy.REACTIVE : fallback, vertex, index, stride,
                        cursor, limit - cursor, mark.material);
                cursor = limit;
                packets++;
                continue;
            }
            Part first = parts.get(i);
            float[] batch = Bounds.empty();
            boolean stable = world && (surface.material().flags() & DrawPolicy.GLINT) == 0;
            boolean reactive = false;
            int begin = i;
            do {
                Part p = parts.get(i++);
                while (next < marks.size() && marks.get(next).start <= p.start) {
                    mark = marks.get(next++);
                }
                reactive |= mark.reactive;
                relative.mul(p.pose, product).get(pose);
                float[] previous = world ? history.record(p.owner, p.part, pose) : null;
                stable &= previous != null;
                Bounds.transform(p.mesh.local(), pose, bounds);
                Bounds.include(batch, bounds);
                writer.rigid(p.mesh.id(), mark.material, p.color, p.overlay, p.light, previous != null,
                        pose, previous == null ? pose : previous, bounds, p.uv);
                cursor = p.end;
            } while (i < parts.size() && parts.get(i).start == cursor);
            writer.instances(surface, reactive ? DrawPolicy.REACTIVE : stable ? DrawPolicy.STABLE : fallback, index, stride, first.start,
                    DrawWriter.RIGID_INSTANCES, i - begin, batch);
            packets++;
        }
        return packets;
    }
}
