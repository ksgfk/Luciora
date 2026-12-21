package dev.luciora.client.mixin.world;

import dev.luciora.client.world.DrawCapture;
import dev.luciora.client.world.DrawPolicy;
import net.minecraft.client.renderer.feature.RenderTypeFeatureRenderer;
import net.minecraft.client.renderer.feature.ShapeOutlineFeatureRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(RenderTypeFeatureRenderer.class)
abstract class ShapeOutlineMixin {
    @Inject(method = "executeGroup", at = @At("HEAD"))
    private void luciora$hit(CallbackInfo ci) {
        if ((Object) this instanceof ShapeOutlineFeatureRenderer) {
            DrawCapture.push(DrawPolicy.Scope.OUTLINE);
        }
    }

    @Inject(method = "executeGroup", at = @At("RETURN"))
    private void luciora$restore(CallbackInfo ci) {
        if ((Object) this instanceof ShapeOutlineFeatureRenderer) {
            DrawCapture.pop();
        }
    }
}
