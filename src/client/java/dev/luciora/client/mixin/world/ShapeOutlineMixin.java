package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.vertex.VertexConsumer;
import dev.luciora.client.world.DrawCapture;
import dev.luciora.client.world.DrawPolicy;
import dev.luciora.client.world.ModelCapture;
import net.minecraft.client.renderer.feature.ModelFeatureRenderer;
import net.minecraft.client.renderer.feature.RenderTypeFeatureRenderer;
import net.minecraft.client.renderer.feature.ShapeOutlineFeatureRenderer;
import net.minecraft.client.renderer.rendertype.RenderType;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(RenderTypeFeatureRenderer.class)
abstract class ShapeOutlineMixin {
    @Inject(method = "getVertexBuilder", at = @At("RETURN"))
    private void luciora$modelBuilder(RenderType type, CallbackInfoReturnable<VertexConsumer> result) {
        if ((Object) this instanceof ModelFeatureRenderer) {
            ModelCapture.modelBuilder(result.getReturnValue(), type);
        }
    }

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
