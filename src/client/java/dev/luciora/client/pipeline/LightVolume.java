package dev.luciora.client.pipeline;

import dev.luciora.bridge.NativeRenderer;
import dev.luciora.client.terrain.TerrainMaterials;
import java.lang.foreign.MemorySegment;
import java.util.Arrays;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.block.BlockStateModelSet;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Holder;
import net.minecraft.core.SectionPos;
import net.minecraft.tags.BiomeTags;
import net.minecraft.tags.FluidTags;
import net.minecraft.world.level.LightLayer;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.biome.Biomes;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.BubbleColumnBlock;
import net.minecraft.world.level.chunk.DataLayer;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.level.chunk.PalettedContainerRO;
import net.minecraft.world.level.chunk.status.ChunkStatus;
import net.minecraft.world.level.levelgen.Heightmap;

/** A section-aligned, camera-relative snapshot of the near field for light transport. */
final class LightVolume {
    static final int EDGE = 7, RADIUS = EDGE / 2;
    static final int MASK_WORDS = 128, WORDS = MASK_WORDS + 64;
    private static final int COUNT = EDGE * EDGE * EDGE;
    private static final int HEADER = NativeRenderer.WORLD_VOLUME_BYTES / Integer.BYTES;
    private static final int DETAIL_INDEX = WORDS * COUNT + WaterInteractions.LIMIT * (WaterInteractions.BLOCKS + 1);
    private static final int DETAIL_WORDS = DETAIL_INDEX + COUNT;
    private static final int REFLECTION_MASK = DETAIL_WORDS + 1, REFLECTION_BASE = DETAIL_WORDS + 2;
    private static final int BUBBLE_COUNT = DETAIL_WORDS + 3, WATER_INDEX = DETAIL_WORDS + 4;
    private static final int BUBBLE_RADIUS = 18;
    private static final int LEVELS = 512, WATER_WORDS = NativeRenderer.WATER_SECTION_BYTES / Integer.BYTES;

    private static final class Brick {
        final int[] data = new int[WORDS];
        SectionPos position;
        LevelChunkSection section;
        PalettedContainerRO<Holder<Biome>> biomes;
        DataLayer sky, block;
        int destination = -1;
        int[] water;
        int[] bubbles;
        int waterSlot = -1;
        int[] optics;
        int opticsOffset = -1;
        int[] detail;
        int detailOffset = -1;
        boolean dirty = true;
        boolean exposureChanged = true;
        boolean samplesChanged = true;
        boolean spores;
    }

    private final Brick[] ring = new Brick[COUNT], detailed = new Brick[COUNT];
    private final LightGeometry geometry = new LightGeometry();
    private final WaterOptics optics = new WaterOptics();
    private Reflections reflections;
    private boolean particles, suspended, ground;
    private int[] bubbleScratch;
    private int detailWords;
    private int[] data = new int[HEADER];
    private int wet;
    private MemorySegment snapshot = MemorySegment.ofArray(data).asReadOnly();
    private final BlockPos.MutableBlockPos cursor = new BlockPos.MutableBlockPos();

    static int slot(int x, int y, int z) {
        return Math.floorMod(x, EDGE) + EDGE * (Math.floorMod(z, EDGE) + EDGE * Math.floorMod(y, EDGE));
    }

    static int address(int x, int y, int z) {
        return (x + EDGE * (z + EDGE * y)) * WORDS;
    }

    void invalidate(int x, int y, int z) {
        // Glass can move the motion-blocking height without affecting
        // sky light. Invalidate the aperture below it even outside Y range.
        int first = slot(x, 0, z);
        for (int i = first; i < COUNT; i += EDGE * EDGE) {
            var brick = ring[i];
            if (brick == null || brick.position.x() != x || brick.position.z() != z) continue;
            if (brick.position.y() == y) brick.dirty = true;
            if (brick.position.y() <= y) brick.exposureChanged = true;
        }
    }

    boolean hasSuspendedMatter() {
        return suspended;
    }

    boolean hasSurfaceMatter() {
        return ground || suspended;
    }

    // Grains inherit a column from their 4 m seed cell. Its centre
    // may lie 12 m above the supporting block. Keep the same conservative
    // 4 m margin as the biome interpolation test for horizontal drift.
    static boolean supportsMotes(int dx, int dy, int dz) {
        return reachesMotes(dx, Math.min(dy + 12, Math.max(0, dy)), dz);
    }

    // Include the interpolation footprint of the 4 m biome samples
    // around the last visible grains, 22 m from the eye.
    static boolean reachesMotes(int dx, int dy, int dz) {
        int x = Math.max(0, Math.max(-dx - 16, dx - 1));
        int y = Math.max(0, Math.max(-dy - 16, dy - 1));
        int z = Math.max(0, Math.max(-dz - 16, dz - 1));
        return x * x + y * y + z * z <= 26 * 26;
    }

    MemorySegment snapshot() {
        return snapshot;
    }

    void extract(ClientLevel level, BlockPos camera, WaterInteractions interactions, boolean coloredShadows, boolean reflect, boolean motes) {
        boolean refresh = geometry.select(TerrainMaterials.current(), coloredShadows);
        refresh |= motes != particles;
        particles = motes;
        suspended = false;
        ground = false;
        if (!motes) bubbleScratch = null;
        int prepared = 0;
        if (interactions != null) interactions.boundaries(level, data, WORDS * COUNT);
        int cx = (camera.getX() >> 4) - RADIUS, cz = (camera.getZ() >> 4) - RADIUS;
        int cy = (camera.getY() >> 4) - RADIUS;
        var chunks = level.getChunkSource();
        var sky = chunks.getLightEngine().getLayerListener(LightLayer.SKY);
        var block = chunks.getLightEngine().getLayerListener(LightLayer.BLOCK);
        beginVolume();
        for (int z = cz; z < cz + EDGE; z++) {
            for (int x = cx; x < cx + EDGE; x++) {
                var chunk = chunks.getChunk(x, z, ChunkStatus.FULL, false);
                for (int y = cy; y < cy + EDGE; y++) {
                    int index = level.getSectionIndexFromSectionY(y);
                    int destination = address(x - cx, y - cy, z - cz);
                    int slot = slot(x, y, z);
                    var brick = ring[slot];
                    if (chunk == null || index < 0 || index >= chunk.getSections().length) {
                        ring[slot] = null;
                        // A previous camera might have populated this output slot.
                        if (data[destination + MASK_WORDS] != 0) Arrays.fill(data, destination, destination + WORDS, 0);
                        continue;
                    }
                    var section = chunk.getSection(index);
                    if (brick == null) ring[slot] = brick = new Brick();
                    if (brick.section != section || brick.position.x() != x || brick.position.y() != y || brick.position.z() != z) {
                        brick.position = SectionPos.of(x, y, z);
                        brick.section = section;
                        brick.dirty = true;
                    }
                    var skyData = sky.getDataLayerData(brick.position);
                    var blockData = block.getDataLayerData(brick.position);
                    boolean biomesChanged = brick.biomes != section.getBiomes();
                    if (refresh || brick.dirty || biomesChanged || brick.sky != skyData || brick.block != blockData) {
                        brick.sky = skyData;
                        brick.block = blockData;
                        if (brick.dirty || refresh) occupancy(brick);
                        if (brick.dirty || biomesChanged || refresh) {
                            brick.biomes = section.getBiomes();
                            brick.exposureChanged = true;
                            brick.optics = brick.water == null ? null : optics.capture(section, brick.water);
                            brick.opticsOffset = -1;
                            brick.waterSlot = -1;
                        }
                        media(level, brick);
                        brick.dirty = false;
                        brick.samplesChanged = true;
                        brick.destination = -1;
                    }
                    if (particles && (!ground || !suspended)) {
                        int dx = (x << 4) - camera.getX();
                        int dy = (y << 4) - camera.getY();
                        int dz = (z << 4) - camera.getZ();
                        if (!suspended && (brick.spores || brick.water != null)) suspended = reachesMotes(dx, dy, dz);
                        if (!ground && !section.hasOnlyAir()) ground = supportsMotes(dx, dy, dz);
                    }
                    if (brick.destination != destination) {
                        System.arraycopy(brick.data, 0, data, destination, WORDS);
                        brick.destination = destination;
                    }
                    if (brick.water != null) {
                        if (brick.exposureChanged) updateExposure(level, chunk, brick);
                        int slotBefore = brick.waterSlot;
                        brick.waterSlot = appendWater(destination / WORDS, brick.water, slotBefore);
                        if (brick.waterSlot != slotBefore) brick.opticsOffset = -1;
                    }
                    if (brick.detail != null || brick.optics != null || brick.bubbles != null) detailed[prepared++] = brick;
                }
            }
        }
        // The sparse shape stream follows all wet bricks. Moving the water
        // boundary invalidates offsets, even when the geometry is unchanged.
        for (int i = 0; i < prepared; ++i) {
            Brick brick = detailed[i];
            if (brick.detail != null)
                brick.detailOffset = appendDetail(brick.destination / WORDS, brick.detail, brick.detailOffset);
            if (brick.optics != null)
                brick.opticsOffset = appendOptics(brick.waterSlot, brick.water, brick.optics, brick.opticsOffset);
        }
        // The particle span is contiguous and independent of the shape and
        // palette caches. Only the distance cutoff moves with the camera.
        for (int i = 0; i < prepared; ++i) {
            Brick brick = detailed[i];
            if (brick.bubbles != null) {
                appendBubbles(brick.bubbles, (brick.position.x() - cx) << 4, (brick.position.y() - cy) << 4,
                        (brick.position.z() - cz) << 4, camera);
            }
            detailed[i] = null;
        }
        if (reflect) {
            var models = Minecraft.getInstance().getModelManager().getBlockStateModelSet();
            if (refresh || reflections == null || reflections.models != models) reflections = new Reflections(models);
            reflections.capture(level, cx + RADIUS, cy + RADIUS, cz + RADIUS);
        } else {
            reflections = null;
        }
        finishVolume();
    }

    void beginVolume() {
        Arrays.fill(data, DETAIL_INDEX, HEADER, 0);
        wet = 0;
        detailWords = 0;
    }

    // Each brick is visited once. Its dense slot is reusable only when the
    // content is unchanged and no preceding insert or removal moved it.
    int appendWater(int index, int[] section, int previousSlot) {
        data[WATER_INDEX + index] = ++wet;
        if (previousSlot != wet) {
            if (data.length < HEADER + wet * WATER_WORDS)
                data = Arrays.copyOf(data, HEADER + Math.min(COUNT, 2 * wet) * WATER_WORDS);
            System.arraycopy(section, 0, data, HEADER + (wet - 1) * WATER_WORDS, WATER_WORDS);
        }
        return wet;
    }

    int appendDetail(int index, int[] section, int previousOffset) {
        int offset = appendWords(section, previousOffset);
        data[DETAIL_INDEX + index] = offset;
        return offset;
    }

    int appendOptics(int slot, int[] water, int[] mixed, int previousOffset) {
        int offset = appendWords(mixed, previousOffset);
        if (offset != previousOffset) {
            int base = HEADER + (slot - 1) * WATER_WORDS;
            for (int word = 0; word < 4; ++word) {
                int bits = water[WaterOptics.MODES + word];
                while (bits != 0) {
                    int shift = Integer.numberOfTrailingZeros(bits) & ~1;
                    int tile = WaterOptics.COLORS + word * 16 + shift / 2;
                    data[base + tile] = offset + water[tile];
                    bits &= ~(3 << shift);
                }
            }
        }
        return offset;
    }

    private int appendWords(int[] section, int previousOffset) {
        int offset = HEADER + wet * WATER_WORDS + detailWords;
        if (offset != previousOffset) {
            int required = offset + section.length;
            if (data.length < required) data = Arrays.copyOf(data, required + (required >> 1));
            System.arraycopy(section, 0, data, offset, section.length);
        }
        detailWords += section.length;
        return offset;
    }

    void appendBubbles(int[] cells, int x, int y, int z, BlockPos camera) {
        int dx = x - (camera.getX() & 15) - RADIUS * 16;
        int dy = y - (camera.getY() & 15) - RADIUS * 16;
        int dz = z - (camera.getZ() & 15) - RADIUS * 16;
        if (dx > BUBBLE_RADIUS || dy > BUBBLE_RADIUS || dz > BUBBLE_RADIUS
                || dx < -BUBBLE_RADIUS - 15 || dy < -BUBBLE_RADIUS - 15 || dz < -BUBBLE_RADIUS - 15) return;
        int offset = HEADER + wet * WATER_WORDS;
        for (int cell : cells) {
            int u = cell & 15, v = cell >> 8 & 15, w = cell >> 4 & 15;
            if (Math.abs(u + dx) > BUBBLE_RADIUS || Math.abs(v + dy) > BUBBLE_RADIUS || Math.abs(w + dz) > BUBBLE_RADIUS) continue;
            if (offset + detailWords == data.length) data = Arrays.copyOf(data, data.length + 1024);
            data[offset + detailWords++] = (x + u) | (z + w) << 7 | (y + v) << 14 | (cell >> 12) << 21;
            data[BUBBLE_COUNT]++;
        }
    }

    void finishVolume() {
        data[DETAIL_WORDS] = detailWords;
        data[HEADER - 1] = wet;
        long bytes = (long)(HEADER + wet * WATER_WORDS + detailWords) * Integer.BYTES;
        if (snapshot.byteSize() != bytes)
            snapshot = MemorySegment.ofArray(data).asReadOnly().asSlice(0, bytes);
    }

    int reserveReflection(int index) {
        int offset = HEADER + wet * WATER_WORDS + detailWords;
        if (data[REFLECTION_MASK] == 0) data[REFLECTION_BASE] = offset;
        data[REFLECTION_MASK] |= 1 << index;
        detailWords += 4096;
        if (offset + 4096 > data.length)
            data = Arrays.copyOf(data, offset + 4096 * Math.min(27 - index, 8));
        return offset;
    }

    void appendMaterials(int[] table, int words) {
        if (words == 0 || data[REFLECTION_MASK] == 0) return;
        int offset = HEADER + wet * WATER_WORDS + detailWords;
        if (offset + words > data.length) data = Arrays.copyOf(data, offset + table.length);
        System.arraycopy(table, 0, data, offset, words);
        detailWords += words;
    }

    static int sampleLight(int sky, int block, boolean wet) {
        return sky | block << 4 | (wet ? 256 : 0);
    }

    // The 27-section pool exists only for a submerged eye. All offsets
    // refer to this frame's packed stream, never to an old ring position.
    private final class Reflections {
        final BlockStateModelSet models;
        private final ReflectionMaterials materials;
        private final Brick[] residents = new Brick[27];
        private final int[] offsets = new int[27];

        Reflections(BlockStateModelSet models) {
            this.models = models;
            materials = new ReflectionMaterials(models);
        }

        void capture(ClientLevel level, int cx, int cy, int cz) {
            for (int i = 0; i < residents.length; i++) {
                var brick = ring[slot(cx + i % 3 - 1, cy + i / 9 - 1, cz + i / 3 % 3 - 1)];
                if (brick == null || brick.section.hasOnlyAir()) {
                    residents[i] = null;
                    continue;
                }
                int offset = reserveReflection(i);
                if (brick == residents[i] && offsets[i] == offset && !brick.samplesChanged) continue;
                residents[i] = brick;
                offsets[i] = offset;
                brick.samplesChanged = false;
                write(level, brick, offset);
            }
            appendMaterials(materials.table(), materials.words());
        }

        private void write(ClientLevel level, Brick brick, int offset) {
            for (int i = 0; i < 4096; i++) {
                int x = i & 15, z = i >> 4 & 15, y = i >> 8;
                if ((brick.data[i >> 5] & (1 << (i & 31))) != 0) {
                    var state = brick.section.getBlockState(x, y, z);
                    cursor.set(brick.position.minBlockX() + x, brick.position.minBlockY() + y, brick.position.minBlockZ() + z);
                    data[offset + i] = materials.sample(level, state, cursor);
                } else {
                    int media = brick.data[MASK_WORDS + (x >> 2) + (z >> 2) * 4 + (y >> 2) * 16];
                    int sky = brick.sky == null ? ((media & 255) + 4) >> 3 : brick.sky.get(x, y, z);
                    int block = brick.block == null ? (((media >> 8) & 255) + 4) >> 3 : brick.block.get(x, y, z);
                    data[offset + i] = sampleLight(sky, block, isWater(brick.water, x, y, z));
                }
            }
        }
    }

    // The low nibble is the lowest cell in each vertical group of eight.
    static void fillWater(int[] section, int x, int y, int z, float height) {
        int word = ((x + 16 * z) << 1) + (y >> 3);
        section[word] |= Math.clamp(Math.round(height * 9), 1, 9) << ((y & 7) * 4);
    }

    static boolean isWater(int[] section, int x, int y, int z) {
        if (section == null) return false;
        int word = ((x + 16 * z) << 1) + (y >> 3);
        return (section[word] & (15 << ((y & 7) * 4))) != 0;
    }

    static void expose(int[] water, int column, int height, boolean rain) {
        int index = LEVELS + 64 + (column >> 2);
        water[index] |= (height + 1 | (rain ? 32 : 0)) << (8 * (column & 3));
    }

    private void updateExposure(ClientLevel level, LevelChunk chunk, Brick brick) {
        int ox = brick.position.minBlockX(), oy = brick.position.minBlockY(), oz = brick.position.minBlockZ();
        int[] water = brick.water;
        Arrays.fill(water, LEVELS + 64, WaterOptics.MODES, 0);
        for (int i = 0; i < 256; ++i) {
            if ((water[2 * i] | water[2 * i + 1]) == 0) continue;
            int x = i & 15, z = i >> 4;
            int top = chunk.getHeight(Heightmap.Types.MOTION_BLOCKING, ox + x, oz + z);
            int y = top - oy;
            if (y < 0 || y >= 16 || !isWater(water, x, y, z)) continue;
            cursor.set(ox + x, top + 1, oz + z);
            var weather = chunk.getBiome(ox + x, top, oz + z).value().getPrecipitationAt(cursor, level.getSeaLevel());
            expose(water, i, y, weather == Biome.Precipitation.RAIN);
        }
        brick.exposureChanged = false;
        brick.waterSlot = -1;
    }

    private void occupancy(Brick brick) {
        brick.exposureChanged = true;
        brick.detail = null;
        brick.detailOffset = -1;
        Arrays.fill(brick.data, 0, MASK_WORDS, 0);
        var section = brick.section;
        int[] previous = brick.water;
        brick.water = null;
        brick.bubbles = null;
        int bubbles = 0;
        if (section.hasOnlyAir()) return;
        for (int i = 0; i < 4096; ++i) {
            var state = section.getBlockState(i & 15, i >> 8, i >> 4 & 15);
            if ((state.isSolidRender() && state.getLightDampening() >= 15) || state.is(Blocks.TINTED_GLASS)) {
                brick.data[i >> 5] |= 1 << (i & 31);
                continue;
            }
            geometry.add(i, state);
            var fluid = state.getFluidState();
            if (fluid.isEmpty() || !fluid.is(FluidTags.SWIMMABLE)) continue;
            if (brick.water == null) {
                if (previous != null) Arrays.fill(previous, 0, LEVELS, 0);
                brick.water = previous == null ? new int[WATER_WORDS] : previous;
            }
            fillWater(brick.water, i & 15, i >> 8, i >> 4 & 15, fluid.getOwnHeight());
            if (particles && state.is(Blocks.BUBBLE_COLUMN)) {
                if (bubbleScratch == null) bubbleScratch = new int[4096];
                bubbleScratch[bubbles++] = i | (state.getValue(BubbleColumnBlock.DRAG_DOWN) ? 4096 : 0);
            }
        }
        if (bubbles > 0) brick.bubbles = Arrays.copyOf(bubbleScratch, bubbles);
        brick.detail = geometry.finish();
    }

    private void media(ClientLevel level, Brick brick) {
        brick.spores = false;
        int ox = brick.position.minBlockX(), oy = brick.position.minBlockY(), oz = brick.position.minBlockZ();
        for (int i = 0; i < 64; ++i) {
            int x = i & 3, y = i >> 4, z = i >> 2 & 3;
            int sky = 0, block = 0, water = 0;
            for (int j = 0; j < 8; ++j) {
                int px = x * 4 + 1 + (j & 1) * 2, py = y * 4 + 1 + (j & 2), pz = z * 4 + 1 + (j >> 2) * 2;
                sky += brick.sky != null ? brick.sky.get(px, py, pz)
                        : level.getBrightness(LightLayer.SKY, cursor.set(ox + px, oy + py, oz + pz));
                if (brick.block != null) block += brick.block.get(px, py, pz);
                if (isWater(brick.water, px, py, pz)) ++water;
            }
            // 26.4 biome palettes use block coordinates. Sample the
            // centre of the same 4^3 cell as sky, block and water.
            var biome = brick.section.getBiome(x * 4 + 2, y * 4 + 2, z * 4 + 2);
            int region = region(biome);
            if (region == 3) brick.spores = true;
            brick.data[MASK_WORDS + i] = 0x80000000 | region << 24 | water << 16 | block << 8 | sky;
        }
    }

    private static int region(Holder<Biome> biome) {
        if (biome.is(Biomes.SWAMP) || biome.is(Biomes.MANGROVE_SWAMP)) return 1;
        if (biome.is(Biomes.PALE_GARDEN)) return 2;
        if (biome.is(Biomes.LUSH_CAVES)) return 3;
        if (biome.is(Biomes.DEEP_DARK)) return 4;
        if (biome.is(Biomes.DESERT) || biome.is(BiomeTags.IS_BADLANDS)) return 5;
        if (biome.is(Biomes.BASALT_DELTAS)) return 6;
        if (biome.is(Biomes.SOUL_SAND_VALLEY)) return 7;
        if (biome.is(Biomes.CRIMSON_FOREST)) return 8;
        if (biome.is(Biomes.WARPED_FOREST)) return 9;
        return 0;
    }
}
