package dev.luciora.client.mixin.terrain;

import dev.luciora.client.terrain.sodium.TagArena;
import net.caffeinemc.mods.sodium.client.render.chunk.data.BuiltSectionMeshParts;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;

@Mixin(BuiltSectionMeshParts.class)
abstract class SodiumMeshMixin implements TagArena.Mesh {
    @Unique private long[] luciora$tags;
    @Unique private float[] luciora$bounds;

    @Override
    public long[] luciora$faceTags() {
        return luciora$tags;
    }

    @Override
    public float[] luciora$bounds() {
        return luciora$bounds;
    }

    @Override
    public void luciora$attach(long[] tags, float[] bounds) {
        luciora$tags = tags;
        luciora$bounds = bounds;
    }
}
