package dev.luciora.client.terrain;

import com.mojang.blaze3d.vertex.QuadInstance;
import dev.luciora.client.material.MaterialTable;
import dev.luciora.client.material.PbrAtlases;
import net.fabricmc.fabric.api.client.renderer.v1.mesh.QuadView;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.core.Direction;
import net.minecraft.world.level.CardinalLighting;

/** A section pins its table even if a resource reload starts on the render thread. */
public final class TerrainMaterials implements AutoCloseable {
    private static final ThreadLocal<TerrainMaterials> CURRENT = new ThreadLocal<>();
    private final TerrainMaterials previous;
    private final CardinalLighting lighting;
    public final MaterialTable table = MaterialTable.current();
    private final PbrAtlases pbr = PbrAtlases.active();
    private int material;
    private int ao;
    private boolean prepared;
    private boolean fluid;

    public TerrainMaterials(CardinalLighting lighting) {
        this.lighting = lighting;
        previous = CURRENT.get();
        CURRENT.set(this);
    }

    public static TerrainMaterials current() {
        return CURRENT.get();
    }

    public void block(int id) {
        material = id;
        prepared = false;
        fluid = false;
    }

    public int fluid(int id) {
        int block = material;
        material = id;
        prepared = false;
        fluid = true;
        return block;
    }

    public static void smooth(QuadInstance instance) {
        TerrainMaterials scope = current();
        if (scope != null) {
            scope.ao = 0;
            for (int i = 0; i < 4; i++) {
                scope.ao |= (instance.getBrightness(i) & 255) << (8 * i);
            }
            scope.prepared = true;
        }
    }

    public static void flat() {
        TerrainMaterials scope = current();
        if (scope != null) {
            scope.ao = -1;
            scope.prepared = true;
        }
    }

    public static long face(long pointer, int brightness, BakedQuad quad) {
        TerrainMaterials scope = current();
        if (scope == null) {
            return FaceBuckets.initialize(pointer);
        }
        return scope.face(pointer, brightness, quad.direction(),
                quad.materialInfo() == null ? null : quad.materialInfo().shadeDirectionOverride(),
                scope.pbr == null ? 0 : scope.pbr.flags(quad));
    }

    public static long face(long pointer, int brightness, QuadView quad) {
        TerrainMaterials scope = current();
        return scope == null ? FaceBuckets.initialize(pointer) : scope.face(pointer, brightness,
                quad.lightFace(), quad.shadeDirectionOverride(), scope.pbr == null ? 0 : scope.pbr.flags(quad));
    }

    long face(long pointer, int brightness, Direction direction, Direction override, int flags) {
        int value = -1;
        if (!fluid) {
            if (prepared) {
                value = ao;
            } else {
                // 26.4 encodes unshaded models with a direction override. Use the dimension's own factors.
                value = unshade(brightness, lighting.byFace(override == null ? direction : override));
            }
        }
        prepared = false;
        return FaceBuckets.initialize(pointer, (flags << 16) | (material & 0xFFFF), value);
    }

    public static int unshade(int brightness, float shade) {
        if (!(shade > 0)) {
            return -1;
        }
        int result = 0;
        for (int shift = 0; shift < 32; shift += 8) {
            int channel = brightness >>> shift & 255;
            // Vanilla truncates 255 * 0.5 to 127. Recover exact white at that endpoint.
            int value = channel >= (int) (255 * shade) ? 255 : Math.round(channel / shade);
            result |= Math.clamp(value, 0, 255) << shift;
        }
        return result;
    }

    @Override
    public void close() {
        if (previous == null) {
            CURRENT.remove();
        } else {
            CURRENT.set(previous);
        }
    }
}
