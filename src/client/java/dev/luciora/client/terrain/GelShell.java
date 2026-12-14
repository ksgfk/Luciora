package dev.luciora.client.terrain;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import net.minecraft.client.renderer.block.dispatch.BlockStateModel;
import net.minecraft.client.renderer.block.dispatch.BlockStateModelPart;
import net.minecraft.client.renderer.block.dispatch.SingleVariant;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.core.Direction;
import net.minecraft.util.RandomSource;

/** Closed, concentric gel shells measured in sixteenths of a block. */
final class GelShell {
    private GelShell() {}

    // Test all model faces before neighbour culling. A missing side, a
    // partial rectangle or an unselected variant cannot prove enclosure.
    static int closedWidths(BlockStateModel model) {
        if (!(model instanceof SingleVariant)) return 0;
        var parts = new ArrayList<BlockStateModelPart>();
        model.collectParts(RandomSource.create(0), parts);
        int[] faces = new int[17];
        for (var part : parts) {
            for (var direction : Direction.values())
                for (var quad : part.getQuads(direction)) collect(faces, quad);
            for (var quad : part.getQuads(null)) collect(faces, quad);
        }
        return closedWidths(faces);
    }

    private static void collect(int[] faces, BakedQuad quad) {
        int code = 0;
        for (int i = 0; i < 4; ++i) {
            var v = quad.position(i);
            code = corner(code, v.x(), v.y(), v.z());
        }
        faces[code >> 8] |= side(code);
    }

    static int closedWidths(int[] faces) {
        int closed = 0;
        for (int width = 1; width <= 16; ++width)
            if (faces[width] == 63) closed |= 1 << width;
        return closed;
    }

    // Low eight bits name the visited cube corners in binary XYZ order.
    // All twelve coordinates of a face must agree on the same width.
    static int corner(int code, float x, float y, float z) {
        int width = code == 0 ? Math.round(Math.abs(32 * x - 16)) : code >> 8;
        if (width < 1 || width > 16) return 255;
        if (!endpoint(x, width) || !endpoint(y, width) || !endpoint(z, width)) return 255;
        int index = (x < .5f ? 0 : 1) | (y < .5f ? 0 : 2) | (z < .5f ? 0 : 4);
        return code | width << 8 | 1 << index;
    }

    private static boolean endpoint(float value, int width) {
        return Math.abs(Math.abs(value - .5f) - width / 32f) < 1e-4f;
    }

    static int side(int code) {
        return switch (code & 255) {
            case 0x55 -> 1;
            case 0xaa -> 2;
            case 0x33 -> 4;
            case 0xcc -> 8;
            case 0x0f -> 16;
            case 0xf0 -> 32;
            default -> 0;
        };
    }

    static int material(int closed, ByteBuffer data, int base) {
        if (closed == 0 || closed == 1 << 16) return 0;
        int code = 0;
        for (int i = base; i < base + 128; i += 32)
            code = corner(code, data.getFloat(i), data.getFloat(i + 4), data.getFloat(i + 8));
        int width = code >> 8;
        if (side(code) == 0 || (closed & 1 << width) == 0) return 0;
        // Bit 8 identifies a decoration inside a larger *closed* cube.
        // Bits 18..21 encode the exterior width, zero for a unit cube.
        return closed >> (width + 1) != 0 ? 256 : (width & 15) << 18;
    }
}
