package dev.luciora.client.material;

import dev.luciora.diagnostics.SurfaceMaterial;
import dev.luciora.diagnostics.SurfaceMaterial.Archetype;
import dev.luciora.diagnostics.SurfaceMaterial.Translucency;
import dev.luciora.diagnostics.SurfaceMaterial.Wind;
import net.minecraft.core.BlockPos;
import net.minecraft.tags.BlockTags;
import net.minecraft.world.level.EmptyBlockGetter;
import net.minecraft.world.level.block.LeavesBlock;
import net.minecraft.world.level.block.LiquidBlock;
import net.minecraft.world.level.block.VegetationBlock;
import net.minecraft.world.level.block.sounds.BlockSoundSets;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.material.FluidState;
import net.minecraft.world.level.material.FogType;

final class MaterialDefaults {
    private MaterialDefaults() {
    }

    static SurfaceMaterial fluid(FluidState state) {
        if (state.getType().getFogType() == FogType.WATER) {
            return new SurfaceMaterial(Archetype.WATER, Translucency.REFRACTIVE_FLUID, Wind.NONE,
                    0.05F, 0, 0.02F, 0, 0, 0, 0, 0, 0.5F);
        }
        if (state.getType().getFogType() == FogType.LAVA) {
            return new SurfaceMaterial(Archetype.EMISSIVE, Translucency.NONE, Wind.NONE,
                    0.6F, 0, 0.04F, 1, 0, 0, 0, 0, 1);
        }
        return SurfaceMaterial.DEFAULT;
    }

    static SurfaceMaterial block(BlockState state) {
        if (state.isAir()) {
            return SurfaceMaterial.DEFAULT;
        }
        // A waterlogged solid keeps its own material even when the fluid at this position is water.
        if (state.getBlock() instanceof LiquidBlock) {
            return fluid(state.getFluidState());
        }
        float light = state.getLightEmission() / 15.0F;
        if (state.is(BlockTags.LEAVES) || state.getBlock() instanceof LeavesBlock) {
            return new SurfaceMaterial(Archetype.FOLIAGE_LEAVES, Translucency.NONE, Wind.LEAVES,
                    0.75F, 0, 0.04F, light, 0.4F, 0.6F, 0, 0.5F, 0);
        }
        var sound = state.getSounds().orElse(BlockSoundSets.STONE);
        if ((state.getBlock() instanceof VegetationBlock || state.is(BlockTags.SAPLINGS) || state.is(BlockTags.FLOWERS)
                || state.is(BlockTags.CROPS) || sound == BlockSoundSets.GRASS || sound == BlockSoundSets.WET_GRASS
                || sound == BlockSoundSets.CROP) && state.getCollisionShape(EmptyBlockGetter.INSTANCE, BlockPos.ZERO).isEmpty()) {
            return new SurfaceMaterial(Archetype.FOLIAGE_CROSS, Translucency.NONE, Wind.CROSS_PLANT,
                    0.8F, 0, 0.04F, light, 0.45F, 0.65F, 0.85F, 1, 0);
        }
        if (sound == BlockSoundSets.METAL || sound == BlockSoundSets.COPPER || sound == BlockSoundSets.ANVIL
                || sound == BlockSoundSets.CHAIN || sound == BlockSoundSets.COPPER_BULB || sound == BlockSoundSets.COPPER_GRATE) {
            return new SurfaceMaterial(Archetype.METAL, Translucency.NONE, Wind.NONE,
                    0.35F, 0.9F, 0.65F, light, 0, 0, 0, 0, 0);
        }
        if (sound == BlockSoundSets.GLASS) {
            return new SurfaceMaterial(Archetype.GLASS, Translucency.TRANSLUCENT_SURFACE, Wind.NONE,
                    0.1F, 0, 0.04F, light, 0, 0, 0, 0, 0);
        }
        if (sound == BlockSoundSets.AMETHYST_BLOCK || sound == BlockSoundSets.AMETHYST_CLUSTER) {
            return solid(Archetype.AMETHYST, 0.2F, light, 0);
        }
        if (sound == BlockSoundSets.WOOD || sound == BlockSoundSets.CHERRY_WOOD || sound == BlockSoundSets.NETHER_WOOD
                || sound == BlockSoundSets.BAMBOO_WOOD) {
            return solid(Archetype.WOOD, 0.7F, light, 0.55F);
        }
        if (sound == BlockSoundSets.WOOL) {
            return solid(Archetype.CLOTH, 0.95F, light, 0.85F);
        }
        if (sound == BlockSoundSets.SLIME_BLOCK || sound == BlockSoundSets.HONEY_BLOCK) {
            return new SurfaceMaterial(Archetype.SLIME, Translucency.TRANSLUCENT_SURFACE, Wind.NONE,
                    0.25F, 0, 0.04F, light, 0, 0.4F, 0, 0, 0);
        }
        return solid(light > 0 ? Archetype.EMISSIVE : Archetype.STONE, 0.85F, light, 0.3F);
    }

    private static SurfaceMaterial solid(Archetype archetype, float roughness, float light, float porosity) {
        return new SurfaceMaterial(archetype, Translucency.NONE, Wind.NONE,
                roughness, 0, 0.04F, light, porosity, 0, 0, 0, 0);
    }
}
