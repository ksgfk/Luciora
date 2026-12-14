package dev.luciora.client.pipeline;

import dev.luciora.client.terrain.SectionClimate;
import java.util.Arrays;
import net.minecraft.core.Holder;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.chunk.LevelChunkSection;

/** Reusable scratch for the wet cells of one section, in 4x4x4 tiles. */
final class WaterOptics {
    static final int COLORS = 512;
    static final int MODES = COLORS + 64 + 64;

    private final int[] samples = new int[64];
    private final int[] colors = new int[4];
    private final int[] tail = new int[4096];
    private int words;

    int[] capture(LevelChunkSection section, int[] water) {
        Holder<Biome> last = null;
        int value = 0;
        words = 0;
        for (int tile = 0; tile < 64; ++tile) {
            long wet = 0;
            for (int i = 0; i < 64; ++i) {
                int x = ((tile & 3) << 2) | (i & 3);
                int z = (tile & 12) | ((i >> 2) & 3);
                int y = (tile >> 4 << 2) | (i >> 4);
                if (!LightVolume.isWater(water, x, y, z)) continue;
                var biome = section.getBiome(x, y, z);
                if (biome != last) {
                    value = (biome.value().getWaterColor() & 0xffffff) | Math.round(255 * SectionClimate.turbidity(biome)) << 24;
                    last = biome;
                }
                samples[i] = value;
                wet |= 1L << i;
            }
            encode(water, tile, samples, wet);
        }
        return finish();
    }

    // Dry cells use the first wet colour. They neither create a second
    // palette entry nor leak values retained in scratch by a previous tile.
    void encode(int[] water, int tile, int[] values, long wet) {
        int mode = 0;
        int first = wet == 0 ? 0 : values[Long.numberOfTrailingZeros(wet)];
        int size = 1;
        colors[0] = first;
        for (long bits = wet; bits != 0; bits &= bits - 1) {
            int value = values[Long.numberOfTrailingZeros(bits)];
            int index = 0;
            while (index < size && colors[index] != value) ++index;
            if (index == size) {
                if (size == 4) {
                    mode = 3;
                    break;
                }
                colors[size++] = value;
                mode = size == 2 ? 1 : 2;
            }
        }
        int shift = 2 * (tile & 15);
        int field = MODES + (tile >> 4);
        water[field] = (water[field] & ~(3 << shift)) | mode << shift;
        water[COLORS + tile] = mode == 0 ? first : words;
        if (mode == 0) return;
        if (mode == 3) {
            for (int i = 0; i < 64; ++i)
                tail[words++] = (wet & (1L << i)) != 0 ? values[i] : first;
            return;
        }
        for (int i = 0; i < mode * 2; ++i) tail[words++] = i < size ? colors[i] : first;
        Arrays.fill(tail, words, words + mode * 2, 0);
        for (long bits = wet; bits != 0; bits &= bits - 1) {
            int i = Long.numberOfTrailingZeros(bits);
            int index = 0;
            while (colors[index] != values[i]) ++index;
            int bit = i * mode;
            tail[words + (bit >> 5)] |= index << (bit & 31);
        }
        words += mode * 2;
    }

    int[] finish() {
        return words == 0 ? null : Arrays.copyOf(tail, words);
    }
}
