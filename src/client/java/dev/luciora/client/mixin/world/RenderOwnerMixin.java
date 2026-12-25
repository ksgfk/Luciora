package dev.luciora.client.mixin.world;

import dev.luciora.client.world.ModelCapture;
import net.minecraft.client.renderer.blockentity.state.BlockEntityRenderState;
import net.minecraft.client.renderer.entity.state.EntityRenderState;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;

@Mixin({EntityRenderState.class, BlockEntityRenderState.class})
abstract class RenderOwnerMixin implements ModelCapture.Owner {
    @Unique
    private long luciora$key;
    @Unique
    private int luciora$material;

    @Override
    public long luciora$owner() {
        return luciora$key;
    }

    @Override
    public int luciora$material() {
        return luciora$material;
    }

    @Override
    public void luciora$owner(long key, int material) {
        luciora$key = key;
        luciora$material = material;
    }
}
