package dev.luciora.client.mixin.world;

import net.minecraft.util.random.WeightedList;
import net.minecraft.client.renderer.block.dispatch.BlockStateModel;
import net.minecraft.client.renderer.block.dispatch.WeightedVariants;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(WeightedVariants.class)
public interface WeightedVariantsAccessor {
    @Accessor("list")
    WeightedList<BlockStateModel> luciora$models();
}
