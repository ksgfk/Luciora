package dev.luciora.client.world;

import java.util.IdentityHashMap;
import java.util.List;

import dev.luciora.client.SceneResources;
import net.minecraft.client.model.geom.ModelPart;

/** Static topology belongs to one model set. IDs never alias a retired part. */
final class RigidMeshes {
    record Mesh(int id, int quads, float[] local) {
    }

    record Geometry(Mesh mesh, float[] vertices) {
    }

    private final IdentityHashMap<ModelPart, Mesh> meshes = new IdentityHashMap<>();
    private int sequence;

    Mesh get(ModelPart part, List<ModelPart.Cube> cubes) {
        if (cubes.isEmpty()) {
            return null;
        }
        Mesh cached = meshes.get(part);
        if (cached != null || meshes.containsKey(part)) {
            return cached;
        }
        Geometry geometry = inspect(cubes, sequence + 1);
        Mesh mesh = geometry == null ? null : geometry.mesh;
        if (mesh != null) {
            sequence = mesh.id;
            SceneResources.upsertRigidMesh(mesh.id, mesh.quads, mesh.local, geometry.vertices);
        }
        meshes.put(part, mesh);
        return mesh;
    }

    // Cube.minX etc. exclude inflation. Only the emitted polygon coordinates describe the actual geometry.
    static Geometry inspect(List<ModelPart.Cube> cubes, int id) {
        int quads = 0;
        for (var cube : cubes) {
            if (cube.getClass() != ModelPart.Cube.class) {
                return null;
            }
            quads = Math.addExact(quads, cube.polygons.length);
        }
        if (quads == 0) {
            return null;
        }
        float[] local = Bounds.empty();
        float[] vertices = new float[Math.multiplyExact(quads, 4 * 8)];
        int offset = 0;
        for (var cube : cubes) {
            for (var polygon : cube.polygons) {
                var normal = polygon.normal();
                if (polygon.vertices().length != 4 || !normal.isFinite()
                        || normal.x() == 0 && normal.y() == 0 && normal.z() == 0) {
                    return null;
                }
                for (var v : polygon.vertices()) {
                    if (!Float.isFinite(v.u()) || !Float.isFinite(v.v())) {
                        return null;
                    }
                    vertices[offset++] = v.worldX();
                    vertices[offset++] = v.worldY();
                    vertices[offset++] = v.worldZ();
                    vertices[offset++] = normal.x();
                    vertices[offset++] = normal.y();
                    vertices[offset++] = normal.z();
                    vertices[offset++] = v.u();
                    vertices[offset++] = v.v();
                    local[0] = Math.min(local[0], v.worldX());
                    local[1] = Math.min(local[1], v.worldY());
                    local[2] = Math.min(local[2], v.worldZ());
                    local[3] = Math.max(local[3], v.worldX());
                    local[4] = Math.max(local[4], v.worldY());
                    local[5] = Math.max(local[5], v.worldZ());
                }
            }
        }
        return Bounds.finite(local) ? new Geometry(new Mesh(id, quads, local), vertices) : null;
    }

    void clear() {
        for (Mesh mesh : meshes.values()) {
            if (mesh != null) {
                SceneResources.removeRigidMesh(mesh.id);
            }
        }
        meshes.clear();
    }
}
