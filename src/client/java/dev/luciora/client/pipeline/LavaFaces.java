package dev.luciora.client.pipeline;

import java.util.BitSet;
import java.util.List;

/** Reusable section scratch. Face order matches the native cube projection (+X, -X, +Y, -Y, +Z, -Z). */
final class LavaFaces {
    static final int DISK = 7 << 7;
    private static final int FULL = 9;
    private final BitSet used = new BitSet(6 * 16 * 16);
    private final byte[] levels = new byte[6 * 16 * 16 * 16];

    void put(int face, int x, int y, int z, int ninths) {
        int axis = face >> 1;
        int plane = axis == 0 ? x : axis == 1 ? y : z;
        int u = axis == 0 ? z : x;
        int v = axis == 1 ? z : y;
        int tile = (face * 16 + plane) * 16 + (v >> 2) * 4 + (u >> 2);
        used.set(tile);
        levels[tile * 16 + (v & 3) * 4 + (u & 3)] = (byte)ninths;
    }

    // Bound the disk approximation to four blocks in each tangent direction.
    // An empty cell, a different surface height or a solid divider ends a patch.
    void flush(List<BlockEmitters.Source> output) {
        for (int tile = used.nextSetBit(0); tile >= 0; tile = used.nextSetBit(tile + 1)) {
            int face = tile >> 8;
            int axis = face >> 1;
            for (int i = 0; i < 16; i++) {
                int cell = tile * 16 + i;
                int level = levels[cell];
                if (level == 0) continue;
                int width = 1;
                while ((i & 3) + width < 4 && levels[cell + width] == level) width++;
                int rows = 1;
                if (axis == 1 || level == FULL) {
                    while ((i >> 2) + rows < 4 && matches(cell + rows * 4, width, level)) rows++;
                }
                for (int row = 0; row < rows; ++row)
                    for (int col = 0; col < width; ++col) levels[cell + row * 4 + col] = 0;
                float fill = level / (float)FULL;
                float height = axis == 1 ? rows : rows * fill;
                float plane = (tile >> 4 & 15) + ((face & 1) != 0 ? 0 : axis == 1 ? fill : 1);
                float u = (tile & 3) * 4 + (i & 3) + width * .5f;
                float v = (tile & 12) + (i >> 2) + height * .5f;
                // Squared light level carries flux, hence the square root of the emitting area.
                output.add(new BlockEmitters.Source(axis == 0 ? plane : u, axis == 1 ? plane : v,
                        axis == 2 ? plane : axis == 1 ? v : u, BlockEmitters.MOLTEN, 15 * (float)Math.sqrt(width * height),
                        BlockEmitters.LAVA | BlockEmitters.THERMAL | (face + 1) << 7,
                        1, (float)Math.sqrt(width * height / Math.PI)));
            }
        }
        used.clear();
    }

    private boolean matches(int start, int width, int level) {
        for (int i = 0; i < width; i++) if (levels[start + i] != level) return false;
        return true;
    }
}
