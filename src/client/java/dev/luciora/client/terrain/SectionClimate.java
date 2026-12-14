package dev.luciora.client.terrain;

import net.minecraft.client.SectionUpdateTracker;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Holder;
import net.minecraft.world.level.BlockGetter;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.biome.Biomes;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.PalettedContainerRO;
import net.minecraft.world.level.chunk.status.ChunkStatus;
import net.minecraft.world.level.levelgen.Heightmap;

/** Client-thread snapshot. Neither precipitation nor water optics query live chunks during compilation. */
public final class SectionClimate {
    private final byte[] exposure = new byte[256];
    private final short[] crests;
    private final PalettedContainerRO<Holder<Biome>> waterBiomes;

    public SectionClimate(ClientLevel level, int x, int y, int z) {
        var chunk = level.getChunkSource().getChunk(x, z, ChunkStatus.FULL, false);
        int index = level.getSectionIndexFromSectionY(y);
        if (chunk == null || index < 0 || index >= chunk.getSections().length) {
            waterBiomes = null;
            crests = null;
            return;
        }
        // Keep the compact biome palette in its native block resolution.
        // A pending compiler may outlive a biome-only packet or section swap.
        var section = chunk.getSection(index);
        waterBiomes = section.maybeHas(state -> !state.getFluidState().isEmpty() || state.is(Blocks.WATER_CAULDRON))
                ? section.getBiomes().copy() : null;
        var pos = new BlockPos.MutableBlockPos();
        // Workers can only query the local mesh neighbourhood. Capture
        // long columns once, and only for sections containing falling fluid.
        crests = section.maybeHas(state -> state.getFluidState().isFalling()) ? new short[256] : null;
        for (int i = 0; i < exposure.length; i++) {
            int bx = x * 16 + (i & 15), bz = z * 16 + (i >> 4);
            if (crests != null) {
                var cap = section.getBlockState(i & 15, 15, i >> 4).getFluidState();
                if (cap.isFalling()) {
                    int crest = (y + 1) * 16;
                    while (crest <= level.getMaxY()) {
                        var above = chunk.getFluidState(pos.set(bx, crest, bz));
                        if (!above.isFalling() || above.getType() != cap.getType()) break;
                        ++crest;
                    }
                    crests[i] = (short)crest;
                }
            }
            int top = chunk.getHeight(Heightmap.Types.MOTION_BLOCKING, bx, bz);
            if ((top >> 4) != y) continue;
            pos.set(bx, top + 1, bz);
            var precipitation = chunk.getBiome(bx, top, bz).value().getPrecipitationAt(pos, level.getSeaLevel());
            int weather = switch (precipitation) {
                case RAIN -> 1;
                case SNOW -> 2;
                case NONE -> 0;
            };
            exposure[i] = (byte)(weather << 4 | top & 15);
        }
    }

    int crest(BlockGetter region, BlockPos pos, BlockState state, BlockPos.MutableBlockPos cursor) {
        int x = pos.getX(), z = pos.getZ();
        int top = (pos.getY() | 15) + 1;
        var type = state.getFluidState().getType();
        for (int y = pos.getY() + 1; y < top; ++y) {
            var above = region.getFluidState(cursor.set(x, y, z));
            if (!above.isFalling() || above.getType() != type) return y;
        }
        return crests == null ? top : crests[(x & 15) | (z & 15) << 4];
    }

    private static void invalidateFall(ClientLevel level, SectionUpdateTracker tracker, BlockPos pos,
                                       BlockState before, BlockState after) {
        var previous = before.getFluidState();
        var current = after.getFluidState();
        if (!previous.isFalling() && !current.isFalling()) return;
        if (previous.isFalling() && current.isFalling() && previous.getType() == current.getType()) return;
        int x = pos.getX(), z = pos.getZ();
        var chunk = level.getChunkSource().getChunk(x >> 4, z >> 4, ChunkStatus.FULL, false);
        if (chunk == null) return;
        var cursor = new BlockPos.MutableBlockPos();
        for (int y = pos.getY() - 1; y >= level.getMinY(); --y) {
            var below = chunk.getFluidState(cursor.set(x, y, z));
            if (!below.isFalling() || (below.getType() != previous.getType() && below.getType() != current.getType())) break;
            if ((y & 15) == 15) tracker.setDirty(x >> 4, y >> 4, z >> 4, false);
        }
    }

    // Changing a roof can move the heightmap across a section boundary. Vanilla
    // invalidates the block neighbourhood, but glass can leave the lower lighting unchanged.
    public static void invalidateExposure(ClientLevel level, SectionUpdateTracker tracker, BlockPos pos, BlockState before, BlockState after) {
        invalidateFall(level, tracker, pos, before, after);
        var blocks = Heightmap.Types.MOTION_BLOCKING.isOpaque();
        boolean covered = blocks.test(after);
        if (covered == blocks.test(before)) return;
        int x = pos.getX(), z = pos.getZ();
        var chunk = level.getChunkSource().getChunk(x >> 4, z >> 4, ChunkStatus.FULL, false);
        if (chunk == null) return;
        int floor = chunk.getHeight(Heightmap.Types.MOTION_BLOCKING, x, z);
        if (floor > pos.getY()) return;
        if (covered) {
            if (floor != pos.getY()) return;
            // A newly placed blocker hides the old surface. Skip empty sections
            // instead of walking down every column through the build height.
            --floor;
            while (floor >= level.getMinY()) {
                var section = chunk.getSection(level.getSectionIndex(floor));
                if (section.hasOnlyAir()) {
                    floor = (floor & ~15) - 1;
                } else if (blocks.test(section.getBlockState(x & 15, floor & 15, z & 15))) {
                    break;
                } else {
                    --floor;
                }
            }
        }
        if (floor >= level.getMinY() && (floor >> 4) != (pos.getY() >> 4))
            tracker.setDirty(x >> 4, floor >> 4, z >> 4, false);
    }

    // Store four two-bit corner heights on the top face. A drop on any incident
    // cell drains a corner. Raised neighbours retain water on the lower block.
    static int drainage(BlockGetter region, BlockPos pos, BlockPos.MutableBlockPos cursor) {
        int below = 0, above = 0;
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dz == 0) continue;
                int bit = 1 << (dx + 1 + 3 * (dz + 1));
                cursor.set(pos.getX() + dx, pos.getY(), pos.getZ() + dz);
                if (!region.getBlockState(cursor).isCollisionShapeFullBlock(region, cursor)) {
                    below |= bit;
                } else {
                    cursor.setY(pos.getY() + 1);
                    if (region.getBlockState(cursor).isCollisionShapeFullBlock(region, cursor)) above |= bit;
                }
            }
        }
        return corners(below, above);
    }

    static int corners(int below, int above) {
        int result = 0;
        for (int i = 0; i < 4; ++i) {
            int mask = 0b011_011 << ((i & 1) + 3 * (i >> 1));
            if ((below & mask) == 0)
                result |= Math.min(3, 1 + Integer.bitCount(above & mask)) << (2 * i);
        }
        return result;
    }

    public static float turbidity(Holder<Biome> biome) {
        if (biome.is(Biomes.MANGROVE_SWAMP)) return 1;
        if (biome.is(Biomes.SWAMP)) return .89f;
        if (biome.is(Biomes.WARM_OCEAN) || biome.is(Biomes.LUSH_CAVES)) return .055f;
        if (biome.is(Biomes.LUKEWARM_OCEAN) || biome.is(Biomes.DEEP_LUKEWARM_OCEAN)) return .10f;
        if (biome.is(Biomes.DEEP_OCEAN) || biome.is(Biomes.DEEP_COLD_OCEAN)) return .14f;
        if (biome.value().getBaseTemperature() < .15f) return .17f;
        return .26f;
    }

    int material(BlockPos pos, boolean water) {
        int x = pos.getX() & 15, z = pos.getZ() & 15, y = pos.getY() & 15;
        int column = exposure[x | z << 4];
        int weather = (column & 15) == y ? column >> 4 : 0;
        int suspended = water && waterBiomes != null ? Math.round(255 * turbidity(waterBiomes.get(x, y, z))) : 0;
        return weather << 22 | suspended << 24;
    }
}
