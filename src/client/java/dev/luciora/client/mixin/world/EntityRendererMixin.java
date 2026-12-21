package dev.luciora.client.mixin.world;

import dev.luciora.client.material.MaterialTable;
import dev.luciora.client.world.ModelCapture;
import net.minecraft.client.renderer.entity.EntityRenderer;
import net.minecraft.client.renderer.entity.state.EntityRenderState;
import net.minecraft.world.entity.Display.BlockDisplay;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.entity.item.ItemEntity;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(EntityRenderer.class)
abstract class EntityRendererMixin {
    @Inject(method = "extractRenderState", at = @At("RETURN"))
    private void luciora$extract(Entity entity, EntityRenderState state, float tick, CallbackInfo ci) {
        var table = MaterialTable.current();
        int material = switch (entity) {
            case BlockDisplay display -> table.forBlock(display.getBlockState());
            case ItemEntity drop -> table.forItem(drop.getItem().getItem());
            default -> table.forEntity(entity.getType());
        };
        ((ModelCapture.Owner) state).luciora$owner(ModelCapture.entityKey(entity.getId()), material);
    }
}
