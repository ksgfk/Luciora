package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.vertex.PoseStack;
import dev.luciora.client.world.PartMotion;
import net.minecraft.client.renderer.SubmitNodeCollector;
import net.minecraft.client.renderer.entity.layers.ItemInHandLayer;
import net.minecraft.client.renderer.entity.state.ArmedEntityRenderState;
import net.minecraft.client.renderer.item.ItemStackRenderState;
import net.minecraft.world.entity.HumanoidArm;
import net.minecraft.world.item.ItemStack;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(ItemInHandLayer.class)
abstract class ItemInHandLayerMixin {
    @Inject(method = "submitArmWithItem", at = @At(value = "INVOKE",
        target = "Lnet/minecraft/client/renderer/item/ItemStackRenderState;submit(Lcom/mojang/blaze3d/vertex/PoseStack;Lnet/minecraft/client/renderer/SubmitNodeCollector;III)V"))
    private void luciora$handEmitter(ArmedEntityRenderState owner, ItemStackRenderState item, ItemStack stack, HumanoidArm arm,
                                    PoseStack pose, SubmitNodeCollector collector, int light, CallbackInfo ci) {
        if (PartMotion.active()) PartMotion.itemPosition(arm == HumanoidArm.LEFT, pose.last().pose());
    }
}
