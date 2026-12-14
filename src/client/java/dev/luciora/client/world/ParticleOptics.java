package dev.luciora.client.world;

import net.minecraft.core.particles.ParticleType;
import net.minecraft.core.particles.ParticleTypes;

/** Keeps particle semantics independent of shared sprites and resource pack replacements. */
public final class ParticleOptics {
    public static final int SNOW_COLUMN = 10;

    public interface Carrier {
        void luciora$particleOptics(int kind);
    }

    private ParticleOptics() {}

    // Standard packed light occupies the low eight bits of each half-word.
    // Leave custom formats intact, including extra channels supplied by mods.
    public static int encode(int light, int kind) {
        if (kind == 0 || (light & 0xff00ff00) != 0) return light;
        return light | 0x5000 | (kind & 15) << 8;
    }

    public static int classify(ParticleType<?> type) {
        if (type == ParticleTypes.FLAME || type == ParticleTypes.SMALL_FLAME) return 1;
        if (type == ParticleTypes.SOUL || type == ParticleTypes.SOUL_FIRE_FLAME || type == ParticleTypes.SCULK_SOUL
                || type == ParticleTypes.COPPER_FIRE_FLAME) return 2;
        if (type == ParticleTypes.LAVA || type == ParticleTypes.DRIPPING_LAVA || type == ParticleTypes.FALLING_LAVA
                || type == ParticleTypes.LANDING_LAVA || type == ParticleTypes.DRIPPING_DRIPSTONE_LAVA
                || type == ParticleTypes.FALLING_DRIPSTONE_LAVA) return 3;
        if (type == ParticleTypes.FIREWORK || type == ParticleTypes.FLASH || type == ParticleTypes.EXPLOSION
                || type == ParticleTypes.ELECTRIC_SPARK || type == ParticleTypes.SONIC_BOOM) return 4;
        if (type == ParticleTypes.ENCHANT || type == ParticleTypes.ENCHANTED_HIT || type == ParticleTypes.END_ROD
                || type == ParticleTypes.TOTEM_OF_UNDYING || type == ParticleTypes.GLOW || type == ParticleTypes.GLOW_SQUID_INK
                || type == ParticleTypes.SCULK_CHARGE || type == ParticleTypes.SCULK_CHARGE_POP || type == ParticleTypes.FIREFLY) return 5;
        if (type == ParticleTypes.PORTAL || type == ParticleTypes.REVERSE_PORTAL || type == ParticleTypes.DRAGON_BREATH
                || type == ParticleTypes.DRIPPING_OBSIDIAN_TEAR || type == ParticleTypes.FALLING_OBSIDIAN_TEAR
                || type == ParticleTypes.LANDING_OBSIDIAN_TEAR) return 6;
        if (type == ParticleTypes.SMOKE || type == ParticleTypes.LARGE_SMOKE || type == ParticleTypes.WHITE_SMOKE
                || type == ParticleTypes.CAMPFIRE_COSY_SMOKE || type == ParticleTypes.CAMPFIRE_SIGNAL_SMOKE
                || type == ParticleTypes.POOF || type == ParticleTypes.CLOUD || type == ParticleTypes.DUST_PLUME) return 7;
        if (type == ParticleTypes.CHERRY_LEAVES || type == ParticleTypes.PALE_OAK_LEAVES || type == ParticleTypes.TINTED_LEAVES
                || type == ParticleTypes.RED_POPLAR_LEAVES || type == ParticleTypes.ORANGE_POPLAR_LEAVES
                || type == ParticleTypes.YELLOW_POPLAR_LEAVES || type == ParticleTypes.FALLING_SPORE_BLOSSOM) return 8;
        if (type == ParticleTypes.SPLASH || type == ParticleTypes.BUBBLE || type == ParticleTypes.BUBBLE_COLUMN_UP
                || type == ParticleTypes.BUBBLE_POP || type == ParticleTypes.RAIN || type == ParticleTypes.DRIPPING_WATER
                || type == ParticleTypes.FALLING_WATER || type == ParticleTypes.CURRENT_DOWN) return 9;
        return 0;
    }
}
