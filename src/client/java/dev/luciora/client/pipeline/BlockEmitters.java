package dev.luciora.client.pipeline;

import dev.luciora.bridge.NativeRenderer;
import dev.luciora.client.mixin.world.CandleOffsetsAccessor;
import dev.luciora.client.terrain.AtlasOptics;
import dev.luciora.client.terrain.TerrainMaterials;
import java.util.ArrayList;
import java.util.List;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.core.Direction;
import net.minecraft.core.component.DataComponents;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.world.item.BlockItem;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.item.Items;
import net.minecraft.world.level.block.AbstractCandleBlock;
import net.minecraft.world.level.block.BaseTorchBlock;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.LanternBlock;
import net.minecraft.world.level.block.RespawnAnchorBlock;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.block.state.properties.BlockStateProperties;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.level.chunk.status.ChunkStatus;
import net.minecraft.world.phys.Vec3;

/** Immutable light sources in section coordinates. State inspection is confined to dirty sections. */
final class BlockEmitters {
    static final int FLAME = 4, LAVA = 8, UNPROPAGATED = 64;
    // Index-only tag. The beam is resolved from live block entity data at extraction.
    static final int COLUMN = 1 << 11;
    static final int THERMAL = NativeRenderer.WORLD_LIGHT_BLACKBODY;
    static final int SOUL = 0x21dbff;

    // Nominal incandescent colour temperatures in kelvins. The block's
    // propagated level controls intensity independently of chromaticity.
    static final int TORCH = 2050, MOLTEN = 1500;
    private static final int CANDLE = 1850, LANTERN = 2300, CAMPFIRE = 1950, FURNACE = 1750;
    static final BlockEmitters EMPTY = new BlockEmitters(List.of(), 0);

    record Source(float x, float y, float z, int tint, float level, int flags, float share, float aperture) {
        Source(float x, float y, float z, int tint, float level, int flags) {
            this(x, y, z, tint, level, flags, 1, 0);
        }
    }
    final List<Source> sources;

    // Keep the seam dependency even when every lava face is currently sealed.
    final int boundaryMask;

    private BlockEmitters(List<Source> sources, int boundaryMask) {
        this.sources = sources;
        this.boundaryMask = boundaryMask;
    }

    static boolean emitting(BlockState state) {
        return state.getLightEmission() > 0 || state.is(Blocks.REDSTONE_WIRE) && state.getValue(BlockStateProperties.POWER) != 0;
    }

    // Stacks can carry a state different from the block's default, for
    // example a charged anchor, lit copper bulb or extinguished campfire.
    static Source item(ItemStack stack) {
        if (stack.isEmpty()) return null;
        var item = stack.getItem();
        if (item == Items.LAVA_BUCKET) return new Source(0, 0, 0, MOLTEN, 15, LAVA | THERMAL);
        if (item == Items.GLOW_BERRIES) return new Source(0, 0, 0, 0xff9133, 7, 0);
        if (item == Items.GLOW_INK_SAC || item == Items.GLOW_ITEM_FRAME)
            return new Source(0, 0, 0, 0x1affd6, 6, 0);
        if (item == Items.GLOWSTONE_DUST) return new Source(0, 0, 0, 0xffb842, 8, 0);
        if (item == Items.BLAZE_ROD || item == Items.FIRE_CHARGE) return new Source(0, 0, 0, TORCH, 9, FLAME | THERMAL);
        if (item == Items.END_CRYSTAL) return new Source(0, 0, 0, 0xe751ff, 12, 0);
        if (!(item instanceof BlockItem block)) return null;
        var state = block.getBlock().defaultBlockState();
        var properties = stack.get(DataComponents.BLOCK_STATE);
        if (properties != null) state = properties.apply(state);
        if (!emitting(state)) return null;
        var emitter = source(0, 0, 0, state);
        // A carried item has no fixed orientation in the block grid.
        if (emitter.aperture() > 0) return new Source(0, 0, 0, emitter.tint(), emitter.level(), emitter.flags() & ~LavaFaces.DISK);
        return emitter;
    }

    // Front-face U runs toward +X on south faces and -Z on east faces.
    // With identical on/off sprites use the whole face as the aperture.
    static Source burner(int x, int y, int z, Direction facing, int level, AtlasOptics.Aperture opening) {
        float u = opening == null ? 0 : opening.u() - .5f;
        float h = opening == null ? .5f : 1 - opening.v();
        float radius = opening == null ? (float)Math.sqrt(1 / Math.PI) : opening.radius();
        int axis = facing.getAxis() == Direction.Axis.X ? 0 : 4;
        int face = axis + (facing.getAxisDirection() == Direction.AxisDirection.POSITIVE ? 1 : 2);
        int dx = facing.getStepX(), dz = facing.getStepZ();
        return new Source(x + .5f + .5f * dx + u * dz, y + h, z + .5f + .5f * dz - u * dx,
                          FURNACE, level, FLAME | THERMAL | face << 7, 1, radius);
    }

    private static int chromaticFire(boolean copper) {
        var materials = TerrainMaterials.current();
        int swatch = materials == null ? -1 : materials.flameTint(copper);
        return swatch >= 0 ? swatch : copper ? 0x62ff62 : SOUL;
    }

    static Source source(int x, int y, int z, BlockState state) {
        var block = state.getBlock();
        String name = BuiltInRegistries.BLOCK.getKey(block).getPath();
        int power = state.getLightEmission();
        int tint = 0xff9935, flags = 0;
        float dx = .5f, dy = .5f, dz = .5f;
        if (block == Blocks.REDSTONE_WIRE) {
            power = state.getValue(BlockStateProperties.POWER);
            return new Source(x + dx, y + .07f, z + dz, 0xff0902, power * .3f, UNPROPAGATED);
        }
        if (state.hasProperty(BlockStateProperties.CANDLES))
            power = state.getValue(BlockStateProperties.LIT) ? 3 * state.getValue(BlockStateProperties.CANDLES) : 0;
        if (block == Blocks.RESPAWN_ANCHOR) power = 15 * state.getValue(RespawnAnchorBlock.CHARGE) / 4;
        if (block == Blocks.LAVA || block == Blocks.LAVA_CAULDRON || block == Blocks.MAGMA_BLOCK) {
            tint = MOLTEN;
            flags = LAVA | THERMAL;
        } else if (name.contains("redstone")) {
            tint = block == Blocks.REDSTONE_LAMP ? 0xff651d : 0xff0c03;
        } else if (name.contains("copper_bulb")) {
            tint = name.contains("oxidized") ? 0x86ffd1 : name.contains("weathered") ? 0xd6ec88
                    : name.contains("exposed") ? 0xffb457 : 0xff812f;
        } else if (block == Blocks.TRIAL_SPAWNER || block == Blocks.VAULT) {
            boolean ominous = state.getValueOrElse(BlockStateProperties.OMINOUS, false);
            tint = ominous ? chromaticFire(false) : TORCH;
            flags = ominous ? FLAME : FLAME | THERMAL;
        } else if (name.contains("torch") || name.contains("lantern") && block != Blocks.SEA_LANTERN
                || name.contains("campfire") || name.contains("candle") || block == Blocks.FIRE || block == Blocks.SOUL_FIRE) {
            boolean copper = name.contains("copper");
            if (copper || name.startsWith("soul_")) {
                flags = FLAME;
                tint = chromaticFire(copper);
            } else {
                flags = FLAME | THERMAL;
                tint = name.contains("candle") ? CANDLE : name.contains("lantern") ? LANTERN
                        : name.contains("campfire") || block == Blocks.FIRE ? CAMPFIRE : TORCH;
            }
        } else if (block == Blocks.FURNACE || block == Blocks.BLAST_FURNACE || block == Blocks.SMOKER) {
            var atlas = TerrainMaterials.current();
            var opening = atlas == null ? null : atlas.burner(block);
            return burner(x, y, z, state.getValue(BlockStateProperties.HORIZONTAL_FACING), power, opening);
        } else if (block == Blocks.PEARLESCENT_FROGLIGHT) tint = 0xff85ee;
        else if (block == Blocks.OCHRE_FROGLIGHT || block == Blocks.GLOWSTONE) tint = 0xffb842;
        else if (block == Blocks.VERDANT_FROGLIGHT) tint = 0x64ff96;
        else if (block == Blocks.SEA_LANTERN || block == Blocks.GLOW_LICHEN || block == Blocks.CONDUIT) tint = 0x79ffeb;
        else if (block == Blocks.END_ROD || block == Blocks.BEACON) tint = 0xd0deff;
        else if (block == Blocks.SHROOMLIGHT || block == Blocks.BREWING_STAND) tint = 0xff5f0c;
        else if (block == Blocks.CRYING_OBSIDIAN || block == Blocks.RESPAWN_ANCHOR || name.contains("amethyst")
                || name.contains("portal") || block == Blocks.END_GATEWAY) tint = 0xae41ff;
        else if (name.startsWith("sculk")) tint = SOUL;
        if (block instanceof BaseTorchBlock) {
            return torch(x, y, z, tint, power, flags, state.getValueOrElse(BlockStateProperties.HORIZONTAL_FACING, Direction.UP));
        }
        if (block instanceof LanternBlock)
            dy = state.getValueOrElse(BlockStateProperties.HANGING, false) ? 4.5f / 16 : 3.5f / 16;
        if (block == Blocks.BEACON || block == Blocks.END_GATEWAY) flags |= COLUMN;
        return new Source(x + dx, y + dy, z + dz, tint, power, flags);
    }

    // Use the flame position from the standing and wall torches' animateTick.
    // The facing points away from the wall. Redstone dust jitters about this mean.
    static Source torch(int x, int y, int z, int tint, int power, int flags, Direction facing) {
        return new Source(x + .5f - .27f * facing.getStepX(), y + (facing == Direction.UP ? .70f : .92f),
                          z + .5f - .27f * facing.getStepZ(), tint, power, flags);
    }

    // A group retains the propagated block level and its falloff radius.
    // Only its radiant intensity is divided among the individual wicks.
    static void candles(List<Source> points, Source group, int count, Iterable<Vec3> offsets) {
        for (var wick : offsets) {
            points.add(new Source(group.x - .5f + (float)wick.x, group.y - .5f + (float)wick.y,
                                  group.z - .5f + (float)wick.z, group.tint, group.level, group.flags, 1f / count, 0));
        }
    }

    private static final Direction[] FACES = {
            Direction.EAST, Direction.WEST, Direction.UP, Direction.DOWN, Direction.SOUTH, Direction.NORTH
    };

    private static LevelChunkSection[] neighbors(ClientLevel level, LevelChunk owner, int layer) {
        var sections = new LevelChunkSection[FACES.length];
        var pos = owner.getPos();
        for (int face = 0; face < FACES.length; face++) {
            var d = FACES[face];
            int y = layer + d.getStepY();
            if (y < 0 || y >= owner.getSections().length) continue;
            var chunk = y == layer ? level.getChunkSource().getChunk(pos.x() + d.getStepX(), pos.z() + d.getStepZ(),
                    ChunkStatus.FULL, false) : owner;
            if (chunk != null) sections[face] = chunk.getSection(y);
        }
        return sections;
    }

    static BlockEmitters collect(ClientLevel level, LevelChunk owner, int layer, LavaFaces lava) {
        var section = owner.getSection(layer);
        if (section.hasOnlyAir() || !section.maybeHas(BlockEmitters::emitting)) return EMPTY;
        var points = new ArrayList<Source>();
        int boundary = 0;
        LevelChunkSection[] adjacent = null;
        for (int i = 0; i < 4096; i++) {
            int x = i & 15, z = i >> 4 & 15, y = i >> 8;
            var state = section.getBlockState(x, y, z);
            if (!emitting(state)) continue;
            if (!state.is(Blocks.LAVA)) {
                var light = source(x, y, z, state);
                if (state.getBlock() instanceof AbstractCandleBlock candle) {
                    var wicks = ((CandleOffsetsAccessor)candle).luciora$flames(state);
                    candles(points, light, state.getValueOrElse(BlockStateProperties.CANDLES, 1), wicks);
                } else {
                    points.add(light);
                }
                continue;
            }
            int height = Math.clamp(Math.round(state.getFluidState().getOwnHeight() * 9), 1, 9);
            int exposed = 0;
            for (int face = 0; face < FACES.length; face++) {
                var d = FACES[face];
                int a = x + d.getStepX(), b = y + d.getStepY(), c = z + d.getStepZ();
                var other = section;
                if (((a | b | c) & ~15) != 0) {
                    boundary |= 1 << face;
                    if (adjacent == null) adjacent = neighbors(level, owner, layer);
                    other = adjacent[face];
                    if (other == null) {
                        // An absent chunk has unknown opacity. Never request a load just to emit light.
                        if (b == 16 && layer + 1 == owner.getSections().length) exposed |= 1 << face;
                        continue;
                    }
                }
                var neighbor = other.getBlockState(a & 15, b & 15, c & 15);
                if (neighbor.is(Blocks.LAVA)) {
                    if (face == 2) height = 9;
                } else if (!neighbor.isSolidRender() || neighbor.getLightDampening() < 15) {
                    exposed |= 1 << face;
                }
            }
            while (exposed != 0) {
                int face = Integer.numberOfTrailingZeros(exposed);
                lava.put(face, x, y, z, face == 3 ? 9 : height);
                exposed &= exposed - 1;
            }
        }
        lava.flush(points);
        return points.isEmpty() && boundary == 0 ? EMPTY : new BlockEmitters(List.copyOf(points), boundary);
    }
}
