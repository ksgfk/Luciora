package dev.luciora.harness.mixin.validation;

import com.mojang.blaze3d.vertex.VertexConsumer;
import dev.luciora.harness.validation.VisualValidation;
import net.minecraft.client.model.geom.ModelPart;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.ModifyVariable;

@Mixin(ModelPart.class)
abstract class VisualValidationConsumerMixin {
    @ModifyVariable(method = "render(Lcom/mojang/blaze3d/vertex/PoseStack;Lcom/mojang/blaze3d/vertex/VertexConsumer;III)V", at = @At("HEAD"),
                    argsOnly = true)
    private VertexConsumer
    lucioraHarness$customConsumer(VertexConsumer consumer) {
        return VisualValidation.customModelConsumer(consumer);
    }
}
