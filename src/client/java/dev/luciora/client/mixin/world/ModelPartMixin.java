package dev.luciora.client.mixin.world;

import java.util.List;

import com.llamalad7.mixinextras.sugar.Share;
import com.llamalad7.mixinextras.sugar.ref.LocalIntRef;
import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.blaze3d.vertex.VertexConsumer;
import dev.luciora.client.world.ModelCapture;
import net.minecraft.client.model.geom.ModelPart;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(ModelPart.class)
abstract class ModelPartMixin {
    @Shadow @Final private List<ModelPart.Cube> cubes;

    @Inject(method = "compile", at = @At("HEAD"), cancellable = true)
    private void luciora$start(PoseStack.Pose pose, VertexConsumer builder, int light, int overlay, int color,
                               CallbackInfo ci, @Share("lucioraStart") LocalIntRef start) {
        int cursor = ModelCapture.cursor(builder);
        if (ModelCapture.defer(cursor, (ModelPart) (Object) this, cubes, pose, builder, light, overlay, color)) {
            start.set(-1);
            ci.cancel();
            return;
        }
        start.set(cursor);
    }

    @Inject(method = "compile", at = @At("RETURN"))
    private void luciora$finish(PoseStack.Pose pose, VertexConsumer builder, int light, int overlay, int color,
                                CallbackInfo ci, @Share("lucioraStart") LocalIntRef start) {
        ModelCapture.compiled(start.get(), (ModelPart) (Object) this, cubes, pose, builder, light, overlay, color);
    }
}
