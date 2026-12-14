package dev.luciora.client.terrain;

import dev.luciora.bridge.NativeFrameBuffer;
import dev.luciora.client.mixin.terrain.TextureAtlasAccessor;
import it.unimi.dsi.fastutil.longs.Long2ObjectOpenHashMap;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.IdentityHashMap;
import java.util.Map;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.chunk.RenderSectionRegion;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.core.SectionPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.data.AtlasIds;
import net.minecraft.resources.Identifier;
import net.minecraft.tags.BlockTags;
import net.minecraft.world.item.HoneycombItem;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.WeatheringCopper;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.block.state.properties.BlockStateProperties;
import net.minecraft.world.level.block.state.properties.CreakingHeartState;
import net.minecraft.world.level.block.state.properties.SculkSensorPhase;

/** Immutable for the lifetime of a region snapshot. No calls to the live atlas from compiler threads. */
public final class TerrainMaterials {
    public interface Region {
        TerrainMaterials luciora$materials();
        SectionClimate luciora$climate();
    }

    private static volatile TerrainMaterials current;
    private final Map<Identifier, TextureAtlasSprite> source;
    private final IdentityHashMap<Block, Integer> blocks = new IdentityHashMap<>();
    private final IdentityHashMap<Block, Integer> filters = new IdentityHashMap<>();
    private final Long2ObjectOpenHashMap<Sprite> tiles = new Long2ObjectOpenHashMap<>();
    private final int width, height;
    private final int copperFire, soulFire;
    private final int slimeShells, honeyShells;
    private final IdentityHashMap<Block, AtlasOptics.Aperture> burners = new IdentityHashMap<>();
    private record Sprite(int x, int y, int width, int height, int material, Companions maps, int ore, Sprite next) {}

    record Companions(int origin, int normal, int specular, int extent, int normalSize, int specularSize) {}

    record Companion(int x, int y, int width, int height) {}

    /** Index family and linear RGB8 survival per block, or -1 for a non-filtering material. */
    public int transmission(Block block) {
        return filters.getOrDefault(block, -1);
    }

    /** Peak-normalized linear RGB8 or -1 when a sprite has no chromatic samples. */
    public int flameTint(boolean copper) {
        return copper ? copperFire : soulFire;
    }

    public AtlasOptics.Aperture burner(Block block) {
        return burners.get(block);
    }

    public static TerrainMaterials current() {
        return current;
    }

    public static void select(boolean enabled) {
        if (!enabled) {
            current = null;
            return;
        }
        var atlas = Minecraft.getInstance().getAtlasManager().getAtlasOrThrow(AtlasIds.BLOCKS);
        var sprites = ((TextureAtlasAccessor)atlas).luciora$sprites();
        if (current == null || current.source != sprites)
            current = new TerrainMaterials(sprites, atlas.missingSprite());
    }

    private TerrainMaterials(Map<Identifier, TextureAtlasSprite> sprites, TextureAtlasSprite missing) {
        source = sprites;
        var models = Minecraft.getInstance().getModelManager().getBlockStateModelSet();
        slimeShells = GelShell.closedWidths(models.get(Blocks.SLIME_BLOCK.defaultBlockState()));
        honeyShells = GelShell.closedWidths(models.get(Blocks.HONEY_BLOCK.defaultBlockState()));
        for (Block block : new Block[]{Blocks.FURNACE, Blocks.BLAST_FURNACE, Blocks.SMOKER}) {
            var front = Identifier.withDefaultNamespace("block/" + BuiltInRegistries.BLOCK.getKey(block).getPath() + "_front");
            var aperture = AtlasOptics.aperture(sprites.get(front.withSuffix("_on")), sprites.get(front));
            if (aperture != null) burners.put(block, aperture);
        }
        copperFire = AtlasOptics.flame(sprites.get(Identifier.withDefaultNamespace("block/copper_torch")));
        soulFire = AtlasOptics.flame(sprites.get(Identifier.withDefaultNamespace("block/soul_torch")));
        width = Math.round(missing.contents().width() / (missing.getU1() - missing.getU0()));
        height = Math.round(missing.contents().height() / (missing.getV1() - missing.getV0()));
        for (var block : BuiltInRegistries.BLOCK) {
            var state = block.defaultBlockState();
            var id = BuiltInRegistries.BLOCK.getKey(block);
            int material = classify(id.getPath());
            if (state.is(BlockTags.LEAVES)) material = 16;
            if (state.is(BlockTags.FLOWERS) || state.is(BlockTags.SAPLINGS) || state.is(BlockTags.CROPS)) material = 17;
            if (state.is(BlockTags.WOOL) || state.is(BlockTags.WOOL_CARPETS)) material = 14;
            if (state.is(BlockTags.PLANKS) || state.is(BlockTags.LOGS)) material = 15;
            if (state.is(BlockTags.ICE)) material = 10;
            if (block == Blocks.FIREFLY_BUSH) material = 24;
            var unwaxed = HoneycombItem.WAX_OFF_BY_BLOCK.get().getOrDefault(block, block);
            if (unwaxed instanceof WeatheringCopper copper)
                material = 5 | (copper.getAge().ordinal() << 8) | (unwaxed == block ? 0 : 1024);
            blocks.put(block, material);
            int kind = material & 255;
            if (kind == 10 || kind == 12 || kind == 13 || kind == 23) {
                // Panes use the block texture on their broad faces. Edges do
                // not represent the bulk optical properties of the glass.
                String path = id.getPath();
                if (path.endsWith("_pane")) path = path.substring(0, path.length() - 5);
                if (kind == 23) path = "honey_block_side";
                int value = AtlasOptics.transmission(sprites.get(id.withPath("block/" + path)), material);
                if (value >= 0) filters.put(block, value);
            }
        }
        sprites.forEach((id, sprite) -> {
            // getX/getY start at the padded atlas allocation. Baked UVs address the inner rectangle.
            int x = Math.round(sprite.getU0() * width), y = Math.round(sprite.getV0() * height);
            int w = sprite.contents().width(), h = sprite.contents().height();
            String path = id.getPath();
            int flags = classify(path.substring(path.lastIndexOf('/') + 1)) | (sprite.isAnimated() ? 2048 : 0);
            int ore = (flags & 255) == 7 ? OrePalette.measure(path, sprite) : 0;
            var normal = sprites.get(id.withSuffix("_n"));
            var specular = sprites.get(id.withSuffix("_s"));
            Companion n = companion(normal), s = companion(specular);
            if (n != null) flags |= 1 << 16;
            if (s != null) flags |= 1 << 17;
            var maps = n == null && s == null ? null : encodeMaps(x, y, w, h, n, s);
            for (int j = y >> 4; j <= (y + h - 1) >> 4; ++j) {
                for (int i = x >> 4; i <= (x + w - 1) >> 4; ++i) {
                    long key = (long)j << 32 | i;
                    tiles.put(key, new Sprite(x, y, w, h, flags, maps, ore, tiles.get(key)));
                }
            }
        });
    }

    private Companion companion(TextureAtlasSprite sprite) {
        if (sprite == null) return null;
        return new Companion(Math.round(sprite.getU0() * width), Math.round(sprite.getV0() * height),
                             sprite.contents().width(), sprite.contents().height());
    }

    static Companions encodeMaps(int x, int y, int w, int h, Companion n, Companion s) {
        return new Companions(x | y << 16, n == null ? 0 : n.x | n.y << 16, s == null ? 0 : s.x | s.y << 16,
                              w | h << 16, n == null ? 0 : n.width | n.height << 16, s == null ? 0 : s.width | s.height << 16);
    }

    static int classify(String id) {
        if (id.equals("water") || id.startsWith("water_") && !id.equals("water_cauldron")) return 1;
        if (id.equals("lava") || id.startsWith("lava_") && !id.equals("lava_cauldron")) return 2;
        if (id.endsWith("_ore")) return 7;
        if (id.equals("dried_kelp_block") || id.equals("flower_pot") || id.startsWith("potted_")) return 0;
        if (id.equals("redstone_wire") || id.startsWith("redstone_dust")) return 26;
        if (id.equals("glow_lichen")) return 25;
        if (id.startsWith("firefly_bush")) return 24;
        if (id.startsWith("honey_block")) return 23;
        if (id.contains("copper")) return 5;
        if (id.contains("netherite")) return 21;
        if (id.equals("redstone_block")) return 22;
        if (id.startsWith("iron_") || id.startsWith("raw_iron") || id.contains("anvil") || id.equals("chain")) return 3;
        if (id.contains("gold_block") || id.equals("raw_gold")) return 4;
        if (id.equals("diamond_block") || id.equals("emerald_block") || id.equals("lapis_block")) return 6;
        if (id.contains("polished") || id.contains("quartz") || id.contains("bricks") || id.contains("tiles")) return 8;
        if (id.contains("glazed_terracotta")) return 9;
        if (id.equals("ice") || id.endsWith("_ice")) return 10;
        if (id.contains("amethyst")) return 11;
        if (id.contains("glass_pane")) return 12 | 256;
        if (id.equals("tinted_glass")) return 12 | 512;
        if (id.contains("glass")) return 12;
        if (id.equals("slime_block")) return 13;
        if (id.contains("wool") || id.startsWith("moss_") || id.contains("carpet")) return 14;
        if (id.contains("planks") || id.endsWith("_log") || id.contains("bark")) return 15;
        if (id.contains("leaves")) return 16;
        if (id.contains("vine") || id.contains("hanging_moss") || id.contains("dripleaf") || id.equals("sugar_cane")) return 17;
        if ((id.contains("grass") && !id.startsWith("grass_block")) || id.contains("fern") || id.contains("flower")
                || id.contains("sapling") || id.contains("kelp") || id.contains("bush") || id.contains("roots")) return 17;
        if (id.startsWith("sculk")) return 18;
        if (id.startsWith("creaking_heart")) return 19;
        if (id.contains("obsidian")) return 20;
        return 0;
    }

    // Zero denotes massive quartz. Buds and clusters grow along FACING.
    static int crystalGrowth(Direction direction) {
        return switch (direction) {
            case EAST -> 1;
            case WEST -> 2;
            case UP -> 3;
            case DOWN -> 4;
            case SOUTH -> 5;
            case NORTH -> 6;
        };
    }

    private static Block stem(Block block) {
        if (block == Blocks.KELP_PLANT) return Blocks.KELP;
        if (block == Blocks.WEEPING_VINES_PLANT) return Blocks.WEEPING_VINES;
        if (block == Blocks.CAVE_VINES_PLANT) return Blocks.CAVE_VINES;
        if (block == Blocks.TWISTING_VINES_PLANT) return Blocks.TWISTING_VINES;
        if (block == Blocks.BIG_DRIPLEAF_STEM) return Blocks.BIG_DRIPLEAF;
        return block;
    }

    // Bits 18..21 are shared with the free-corner mask on water faces. The tip
    // of one stem and base of the next must agree even across a section edge.
    static int anchors(int preceding, boolean continues, boolean hanging) {
        int near = Math.min(preceding, 3);
        int far = continues ? Math.min(preceding + 1, 3) : 3;
        return hanging ? far | near << 2 : near | far << 2;
    }

    private static int plant(RenderSectionRegion region, BlockPos pos, Block block, BlockPos.MutableBlockPos neighbor) {
        Block root = stem(block);
        boolean hanging = root == Blocks.VINE || root == Blocks.WEEPING_VINES || root == Blocks.CAVE_VINES
                || root == Blocks.PALE_HANGING_MOSS || root == Blocks.HANGING_ROOTS;
        int step = hanging ? -1 : 1;
        int preceding = 0;
        neighbor.set(pos);
        while (preceding < 3 && stem(region.getBlockState(neighbor.move(0, -step, 0)).getBlock()) == root)
            ++preceding;
        boolean continues = stem(region.getBlockState(neighbor.set(pos).move(0, step, 0)).getBlock()) == root;
        return anchors(preceding, continues, hanging);
    }

    private static int emission(BlockState state, int category) {
        if (category == 26 && state.hasProperty(BlockStateProperties.POWER))
            return state.getValue(BlockStateProperties.POWER);
        if (category == 19 && state.hasProperty(BlockStateProperties.CREAKING_HEART_STATE)) {
            var activity = state.getValue(BlockStateProperties.CREAKING_HEART_STATE);
            return activity == CreakingHeartState.AWAKE ? 15 : activity == CreakingHeartState.DORMANT ? 4 : 0;
        }
        if (category == 18 && (state.getValueOrElse(BlockStateProperties.BLOOM, false)
                || state.getValueOrElse(BlockStateProperties.SHRIEKING, false)
                || state.getValueOrElse(BlockStateProperties.SCULK_SENSOR_PHASE, SculkSensorPhase.INACTIVE) == SculkSensorPhase.ACTIVE))
            return 15;
        return state.getLightEmission();
    }

    private Sprite lookup(float u, float v) {
        int x = (int)(u * width), y = (int)(v * height);
        var s = tiles.get((long)(y >> 4) << 32 | (x >> 4));
        while (s != null && (x < s.x || y < s.y || x >= s.x + s.width || y >= s.y + s.height))
            s = s.next;
        return s;
    }

    static int normal(ByteBuffer data, int base) {
        float ax = data.getFloat(base + 64) - data.getFloat(base);
        float ay = data.getFloat(base + 68) - data.getFloat(base + 4);
        float az = data.getFloat(base + 72) - data.getFloat(base + 8);
        float bx = data.getFloat(base + 96) - data.getFloat(base + 32);
        float by = data.getFloat(base + 100) - data.getFloat(base + 36);
        float bz = data.getFloat(base + 104) - data.getFloat(base + 40);
        float x = ay * bz - az * by, y = az * bx - ax * bz, z = ax * by - ay * bx;
        double length = Math.sqrt(x * x + y * y + z * z);
        if (!(length > 0)) return 127 << 8;
        float scale = (float)(127 / length);
        return (Math.round(x * scale) & 255) | (Math.round(y * scale) & 255) << 8 | (Math.round(z * scale) & 255) << 16;
    }

    static int coordinate(int pos) {
        return Math.clamp((pos & 255) / 15, 0, 15);
    }

    static int includeMaterial(int flags, int material, boolean translucent) {
        if ((material & 0x30000) != 0)
            flags &= ~NativeFrameBuffer.LAYOUT_FLAG_INTRINSIC;
        // Tinted glass blocks emitted light even though the eye can see through it.
        if (translucent)
            return flags | ((material & 1023) == (12 | 512) ? NativeFrameBuffer.LAYOUT_FLAG_HAS_BLOCKERS
                                                           : NativeFrameBuffer.LAYOUT_FLAG_HAS_FILTERS);
        // Leaves, herbs, firefly bushes and lichen all use thin transmission.
        return flags | switch (material & 255) {
            case 16, 17, 24, 25 -> NativeFrameBuffer.LAYOUT_FLAG_HAS_FILTERS;
            default -> NativeFrameBuffer.LAYOUT_FLAG_HAS_BLOCKERS;
        };
    }

    // The two trailing uints in each 26.4 face and baked corner are unused by the Minecraft vertex fetch.
    public int encode(ByteBuffer source, int vertices, SectionPos section, RenderSectionRegion region, int mode) {
        var climate = ((Region)region).luciora$climate();
        var data = source.slice().order(ByteOrder.LITTLE_ENDIAN);
        int faces = vertices / 4, baked = faces * 32;
        if (baked > data.limit() || (data.limit() - baked) % 128 != 0)
            throw new IllegalArgumentException("Invalid section mesh");
        int[] surfaces = new int[(data.limit() - baked) / 128];
        int[] profiles = null;
        for (int i = 0; i < surfaces.length; ++i) {
            int base = baked + i * 128;
            float u = 0, v = 0;
            for (int p = base; p < base + 128; p += 32) {
                u += data.getFloat(p + 12);
                v += data.getFloat(p + 16);
            }
            var sprite = lookup(u * .25f, v * .25f);
            surfaces[i] = sprite == null ? 0 : sprite.material;
            if (sprite != null && sprite.ore != 0) {
                if (profiles == null) profiles = new int[surfaces.length];
                profiles[i] = sprite.ore;
            }
            int normal = normal(data, base);
            data.putInt(base + 24, normal);
            if ((surfaces[i] & 0x30000) == 0) {
                // A single baked vertex load must suffice for intrinsic faces.
                for (int p = base + 32; p < base + 128; p += 32)
                    data.putInt(p + 24, normal);
            } else {
                // The companion shader fetches all four corners. Store the normal
                // once and use two duplicates for exact, independent map sizes.
                data.putInt(base + 28, sprite.maps.origin);
                data.putInt(base + 56, sprite.maps.normalSize);
                data.putInt(base + 60, sprite.maps.normal);
                data.putInt(base + 88, sprite.maps.specularSize);
                data.putInt(base + 92, sprite.maps.specular);
                data.putInt(base + 124, sprite.maps.extent);
            }
        }
        var pos = new BlockPos.MutableBlockPos();
        var neighbor = new BlockPos.MutableBlockPos();
        int flags = NativeFrameBuffer.LAYOUT_FLAG_INTRINSIC;
        for (int p = 0; p < baked; p += 32) {
            int xyz = data.getInt(p);
            pos.set(section.minBlockX() + coordinate(xyz), section.minBlockY() + coordinate(xyz >>> 8), section.minBlockZ() + coordinate(xyz >>> 16));
            var state = region.getBlockState(pos);
            int quad = data.getInt(p + 20);
            int sprite = surfaces[quad];
            int kind = blocks.getOrDefault(state.getBlock(), 0);
            if (kind == 0 || (sprite & 255) == 1 || (sprite & 255) == 2)
                kind = sprite & 255;
            int category = kind & 255;
            int material = kind | (sprite & 0x30800) | emission(state, category) << 12;
            material |= climate.material(pos, category == 1);
            if (category == 13 && state.is(Blocks.SLIME_BLOCK) || category == 23 && state.is(Blocks.HONEY_BLOCK))
                material |= GelShell.material(category == 13 ? slimeShells : honeyShells, data, baked + quad * 128);
            if (category == 11 && state.hasProperty(BlockStateProperties.FACING))
                material |= crystalGrowth(state.getValue(BlockStateProperties.FACING)) << 18;
            if (category == 17 || category == 24)
                material |= plant(region, pos, state.getBlock(), neighbor) << 18;
            int fluid = category == 7 && profiles != null ? profiles[quad] : 0;
            if (category == 1 || category == 2 || !state.getFluidState().isEmpty()) {
                fluid = FluidSurface.describe(region, pos, state, neighbor);
                if (category == 1 && (fluid & FluidSurface.FALL) != 0)
                    fluid = FluidSurface.falling(fluid, climate.crest(region, pos, state, neighbor));
                if (category == 1 && FluidSurface.mobile(fluid)) {
                    int base = baked + quad * 128;
                    material |= FluidSurface.freeCorners(data, base, region, pos, neighbor) << 18;
                }
            }
            if (category != 1) {
                // The high byte belongs to the medium on water, to run-off on dry land.
                if (((material >> 22) & 3) == 1 && data.get(baked + quad * 128 + 25) >= 121
                        && state.isCollisionShapeFullBlock(region, pos))
                    material |= SectionClimate.drainage(region, pos, neighbor) << 24;
            }
            data.putInt(p + 24, material);
            data.putInt(p + 28, fluid);
            flags = includeMaterial(flags, material, mode == 2);
        }
        return mode == 0 ? flags & NativeFrameBuffer.LAYOUT_FLAG_INTRINSIC : flags;
    }
}
