package dev.luciora.client.mixin.world;

import dev.luciora.client.pipeline.WorldEnvironment;
import net.minecraft.client.renderer.state.level.LevelRenderState;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;

@Mixin(LevelRenderState.class)
abstract class LevelRenderStateMixin implements WorldEnvironment.Owner {
    @Unique
    private final WorldEnvironment luciora$environment = new WorldEnvironment();

    @Override
    public WorldEnvironment luciora$environment() {
        return luciora$environment;
    }
}
