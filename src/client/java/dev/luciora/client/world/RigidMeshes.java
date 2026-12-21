package dev.luciora.client.world;

import java.util.IdentityHashMap;
import java.util.List;

import dev.luciora.client.SceneResources;
import net.minecraft.client.model.geom.ModelPart;

/** Static topology belongs to one model set. IDs never alias a retired part. */
final class RigidMeshes {
    record Mesh(int id, int quads, float[] local) {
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
        Mesh mesh = inspect(cubes, sequence + 1);
        if (mesh != null) {
            sequence = mesh.id;
            SceneResources.upsertRigidMesh(mesh.id, mesh.quads, mesh.local);
        }
        meshes.put(part, mesh);
        return mesh;
    }

    // Cube.minX etc. exclude inflation. Only the emitted polygon coordinates describe the actual geometry.
    private static Mesh inspect(List<ModelPart.Cube> cubes, int id) {
        float[] local = Bounds.empty();
        int quads = 0;
        for (var cube : cubes) {
            if (cube.getClass() != ModelPart.Cube.class) {
                return null;
            }
            for (var polygon : cube.polygons) {
                if (polygon.vertices().length != 4) {
                    return null;
                }
                quads++;
                for (var v : polygon.vertices()) {
                    local[0] = Math.min(local[0], v.worldX());
                    local[1] = Math.min(local[1], v.worldY());
                    local[2] = Math.min(local[2], v.worldZ());
                    local[3] = Math.max(local[3], v.worldX());
                    local[4] = Math.max(local[4], v.worldY());
                    local[5] = Math.max(local[5], v.worldZ());
                }
            }
        }
        return quads > 0 && Bounds.finite(local) ? new Mesh(id, quads, local) : null;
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
