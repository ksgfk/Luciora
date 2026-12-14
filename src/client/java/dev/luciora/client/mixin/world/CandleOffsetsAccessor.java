package dev.luciora.client.mixin.world;

import net.minecraft.world.level.block.AbstractCandleBlock;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.phys.Vec3;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Invoker;

@Mixin(AbstractCandleBlock.class)
public interface CandleOffsetsAccessor {
    @Invoker("getParticleOffsets")
    Iterable<Vec3> luciora$flames(BlockState state);
}
