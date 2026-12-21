package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.mojang.blaze3d.vertex.PoseStack;
import dev.luciora.client.world.ModelCapture;
import net.minecraft.client.renderer.SubmitNodeCollection;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(SubmitNodeCollection.class)
abstract class SubmitNodeCollectionMixin {
    // The copied pose travels with the submit through sorting. Its state may just be a boxed chest open fraction.
    @ModifyExpressionValue(method = {"submitModel", "submitCrumblingOverlay"}, at = @At(value = "INVOKE",
            target = "Lcom/mojang/blaze3d/vertex/PoseStack$Pose;copy()Lcom/mojang/blaze3d/vertex/PoseStack$Pose;"))
    private PoseStack.Pose luciora$remember(PoseStack.Pose pose) {
        ModelCapture.submit(pose);
        return pose;
    }
}
