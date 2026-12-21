package dev.luciora.client.mixin.world;

import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(targets = "net.minecraft.client.renderer.state.level.QuadParticleRenderState$Storage")
public interface ParticleStorageAccessor {
    @Accessor("floatValues")
    float[] luciora$values();

    @Accessor("intValues")
    int[] luciora$attributes();

    @Accessor("currentParticleIndex")
    int luciora$count();
}
