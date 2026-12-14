package dev.luciora.client.mixin.world;

import dev.luciora.client.world.PartMotion;
import net.minecraft.client.renderer.entity.state.EntityRenderState;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;

@Mixin(EntityRenderState.class)
abstract class EntityRenderStateMixin implements PartMotion.EntityOwner {
    @Unique
    private int luciora$entityId;

    @Override
    public int luciora$ownerId() {
        return luciora$entityId;
    }

    @Override
    public void luciora$setOwnerId(int id) {
        luciora$entityId = id;
    }
}
