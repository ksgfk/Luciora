package dev.luciora.client.pipeline;

import dev.luciora.client.terrain.TerrainMaterials;
import it.unimi.dsi.fastutil.ints.IntArrayList;
import it.unimi.dsi.fastutil.objects.Reference2IntOpenHashMap;
import java.util.Arrays;
import java.util.IdentityHashMap;
import net.minecraft.core.BlockPos;
import net.minecraft.world.level.EmptyBlockGetter;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.phys.shapes.VoxelShape;

/** Sparse ray intersections for light sources without a raster shadow and for local transmission. */
final class LightGeometry {
    private static final int[] EMPTY = new int[0];
    private final IdentityHashMap<BlockState, int[]> profiles = new IdentityHashMap<>();
    private final Reference2IntOpenHashMap<int[]> slots = new Reference2IntOpenHashMap<>();
    private final int[] rows = new int[256];
    private final IntArrayList indices = new IntArrayList();
    private final IntArrayList palette = new IntArrayList();
    private TerrainMaterials materials;
    private boolean colored;

    boolean select(TerrainMaterials next, boolean filters) {
        if (next == materials && colored == filters) return false;
        materials = next;
        colored = filters;
        profiles.clear();
        return true;
    }

    private int[] describe(BlockState state) {
        int tint = materials == null ? -1 : materials.transmission(state.getBlock());
        if (tint >= 0) {
            if (!colored || (tint & 0xffffff) == 0xffffff) return EMPTY;
            return profile(state.getShape(EmptyBlockGetter.INSTANCE, BlockPos.ZERO), tint);
        }
        if (!state.canOcclude() || state.isSolidRender()) return EMPTY;
        return profile(state.getOcclusionShape(), 0);
    }

    static int[] profile(VoxelShape shape, int tint) {
        if (shape.isEmpty()) return EMPTY;
        var boxes = new IntArrayList();
        // VoxelShape enumerates disjoint boxes. Limit them to this DDA cell
        // so adjacent panes never count the same ray segment twice.
        shape.forAllBoxes((x0, y0, z0, x1, y1, z1) -> {
            int x = unit(x0), y = unit(y0), z = unit(z0);
            int u = unit(x1), v = unit(y1), w = unit(z1);
            if (u > x && v > y && w > z)
                boxes.add(x | y << 5 | z << 10 | (u - 1) << 15 | (v - 1) << 20 | (w - 1) << 25);
        });
        // More complex custom shapes retain the raster shadow path.
        if (boxes.isEmpty() || boxes.size() > 255) return EMPTY;
        int[] result = new int[1 + boxes.size()];
        result[0] = boxes.size() << 24 | (tint & 0xffffff);
        boxes.getElements(0, result, 1, boxes.size());
        // Each shape uses 30 bits. The first box also carries the optical family.
        result[1] |= (tint >>> 24) << 30;
        return result;
    }

    private static int unit(double value) {
        return Math.clamp(Math.round(value * 32), 0, 32);
    }

    void add(int cell, BlockState state) {
        if (state.isAir()) return;
        var profile = profiles.get(state);
        if (profile == null) {
            profile = describe(state);
            profiles.put(state, profile);
        }
        if (profile.length != 0) append(cell, profile);
    }

    // Insertion order is by increasing X + 16 * Z + 256 * Y. Row masks
    // supply the rank of a cell without a 4096-entry lookup table.
    void append(int cell, int[] profile) {
        rows[cell >>> 4] |= 1 << (cell & 15);
        int index = slots.getOrDefault(profile, -1);
        if (index == -1) {
            index = palette.size();
            palette.addElements(index, profile);
            slots.put(profile, index);
        }
        indices.add(index);
    }

    int[] finish() {
        if (indices.isEmpty()) return null;
        int first = rows.length + indices.size();
        int[] result = new int[first + palette.size()];
        int cursor = rows.length;
        for (int i = 0; i < rows.length; ++i) {
            int mask = rows[i];
            if (mask == 0) continue;
            result[i] = mask | (cursor << 16);
            cursor += Integer.bitCount(mask);
        }
        for (int i = 0; i < indices.size(); ++i) result[rows.length + i] = first + indices.getInt(i);
        palette.getElements(0, result, first, palette.size());
        Arrays.fill(rows, 0);
        palette.clear();
        indices.clear();
        slots.clear();
        return result;
    }
}
