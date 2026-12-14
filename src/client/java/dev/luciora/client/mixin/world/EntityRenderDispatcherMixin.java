package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.vertex.PoseStack;
import dev.luciora.client.terrain.TerrainMaterials;
import dev.luciora.client.world.PartMotion;
import net.minecraft.client.renderer.SubmitNodeCollector;
import net.minecraft.client.renderer.entity.EntityRenderDispatcher;
import net.minecraft.client.renderer.entity.state.EntityRenderState;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.world.entity.Entity;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(EntityRenderDispatcher.class)
abstract class EntityRenderDispatcherMixin {
    @Inject(method = "extractEntity", at = @At("RETURN"))
    private void luciora$identify(Entity entity, float partialTick, CallbackInfoReturnable<EntityRenderState> cir) {
        if (TerrainMaterials.current() != null && cir.getReturnValue() instanceof PartMotion.EntityOwner owner) owner.luciora$setOwnerId(entity.getId());
    }

    @Inject(method = "submit", at = @At("HEAD"))
    private void luciora$pushOwner(EntityRenderState state, CameraRenderState camera, double x, double y, double z,
                                PoseStack pose, SubmitNodeCollector collector, CallbackInfo ci) {
        if (PartMotion.active()) PartMotion.push(((PartMotion.EntityOwner)state).luciora$ownerId());
    }

    @Inject(method = "submit", at = @At("RETURN"))
    private void luciora$popOwner(CallbackInfo ci) {
        PartMotion.pop();
    }
}
