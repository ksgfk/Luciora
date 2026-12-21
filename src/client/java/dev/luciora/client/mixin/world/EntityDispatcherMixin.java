package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.vertex.PoseStack;
import dev.luciora.client.world.ModelCapture;
import net.minecraft.client.renderer.SubmitNodeCollector;
import net.minecraft.client.renderer.entity.EntityRenderDispatcher;
import net.minecraft.client.renderer.entity.state.EntityRenderState;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(EntityRenderDispatcher.class)
abstract class EntityDispatcherMixin {
    @Inject(method = "submit", at = @At("HEAD"))
    private void luciora$push(EntityRenderState state, CameraRenderState camera, double x, double y, double z,
                              PoseStack pose, SubmitNodeCollector output, CallbackInfo ci) {
        ModelCapture.push((ModelCapture.Owner) state);
    }

    @Inject(method = "submit", at = @At("RETURN"))
    private void luciora$pop(CallbackInfo ci) {
        ModelCapture.pop();
    }
}
