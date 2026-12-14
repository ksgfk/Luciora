package dev.luciora.client.terrain;

import java.nio.ByteBuffer;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.world.level.BlockGetter;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.BubbleColumnBlock;
import net.minecraft.world.level.block.LayeredCauldronBlock;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.material.Fluids;

/** The face word holds SNORM8 flow XZ, UNORM8 height and flow conditions.
 * Falling water reuses the height and bubble flags for the signed 12-bit crest elevation. */
final class FluidSurface {
    static final int STREAM = 1 << 24, FALL = 2 << 24, CONTAINED = 4 << 24, CAULDRON = 8 << 24;
    static final int LIFT = 16 << 24, DRAG = 32 << 24, IMPACT = 64 << 24;

    private static final Direction[] SIDES = {Direction.EAST, Direction.WEST, Direction.SOUTH, Direction.NORTH};

    private FluidSurface() {}

    static int encode(double x, double z, float height, int flags) {
        int sx = (int)Math.round(Math.clamp(x, -1, 1) * 127);
        int sz = (int)Math.round(Math.clamp(z, -1, 1) * 127);
        return (sx & 255) | (sz & 255) << 8 | Math.round(255 * Math.clamp(height, 0, 1)) << 16 | flags;
    }

    static int describe(BlockGetter region, BlockPos pos, BlockState state, BlockPos.MutableBlockPos neighbor) {
        if (state.is(Blocks.WATER_CAULDRON))
            return encode(0, 0, (6 + 3 * state.getValue(LayeredCauldronBlock.LEVEL)) / 16f, CAULDRON);
        if (state.is(Blocks.LAVA_CAULDRON))
            return encode(0, 0, 15 / 16f, CAULDRON);
        var fluid = state.getFluidState();
        if (fluid.isEmpty()) return 0;
        int flags = fluid.isSource() ? 0 : STREAM;
        if (fluid.isFalling()) flags |= FALL;
        if (state.is(Blocks.BUBBLE_COLUMN))
            flags |= state.getValue(BubbleColumnBlock.DRAG_DOWN) ? DRAG : LIFT;
        else if (!state.is(Blocks.WATER) && !state.is(Blocks.LAVA))
            flags |= CONTAINED;
        var above = region.getFluidState(neighbor.setWithOffset(pos, Direction.UP));
        boolean vanilla = fluid.getType() == Fluids.WATER || fluid.getType() == Fluids.LAVA;
        boolean level = vanilla && !fluid.isFalling();
        if (!fluid.isFalling()) {
            if (above.isFalling()) flags |= IMPACT;
            for (var side : SIDES) {
                var other = region.getFluidState(neighbor.setWithOffset(pos, side));
                if (other != fluid) level = false;
                if (other.isFalling()) flags |= IMPACT;
            }
        }
        // For vanilla flowing fluids every lateral gradient vanishes on a
        // plateau. Preserve the fluid implementation for edges and custom types.
        float height = vanilla ? (above.getType() == fluid.getType() ? 1 : fluid.getOwnHeight()) : fluid.getHeight(region, pos);
        if (level) return encode(0, 0, height, flags);
        var flow = fluid.getFlow(region, pos);
        return encode(flow.x, flow.z, height, flags);
    }

    static int falling(int fluid, int crest) {
        return (fluid & 0x0f00ffff) | (crest & 255) << 16 | (crest & 0xf00) << 20;
    }

    static boolean mobile(int fluid) {
        return fluid != 0 && (fluid & (FALL | CONTAINED | CAULDRON)) == 0;
    }

    // A corner can be shared across four section meshes. Test the identical world-space
    // neighbourhood from every incident face, including the reverse-winding underside.
    static int freeCorners(ByteBuffer data, int base, BlockGetter region, BlockPos pos, BlockPos.MutableBlockPos neighbor) {
        int mask = 0;
        for (int i = 0; i < 4; ++i) {
            int p = base + i * 32;
            if (data.getFloat(p + 4) <= 0) continue;
            int x = pos.getX() + Math.round(data.getFloat(p));
            int z = pos.getZ() + Math.round(data.getFloat(p + 8));
            if (open(region, neighbor, x, pos.getY(), z))
                mask |= 1 << i;
        }
        return mask;
    }

    private static boolean open(BlockGetter region, BlockPos.MutableBlockPos pos, int x, int y, int z) {
        for (int i = 0; i < 4; ++i) {
            int bx = x - (i & 1), bz = z - (i >> 1);
            var state = region.getBlockState(pos.set(bx, y, bz));
            if ((!state.is(Blocks.WATER) && !state.is(Blocks.BUBBLE_COLUMN)) || state.getFluidState().isFalling()
                    || !region.getBlockState(pos.set(bx, y + 1, bz)).isAir()) return false;
        }
        return true;
    }
}
