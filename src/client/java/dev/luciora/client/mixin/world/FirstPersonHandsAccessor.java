package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.vertex.PoseStack;
import net.minecraft.client.renderer.FirstPersonHandsAndItemsRenderer;
import net.minecraft.world.InteractionHand;
import net.minecraft.world.entity.HumanoidArm;
import net.minecraft.world.entity.LivingEntity;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Invoker;

@Mixin(FirstPersonHandsAndItemsRenderer.class)
public interface FirstPersonHandsAccessor {
    @Invoker("applyItemArmTransform")
    void luciora$armPose(PoseStack pose, HumanoidArm arm, float equip);

    @Invoker("applyItemSwingAnimation")
    void luciora$swing(InteractionHand hand, float progress, PoseStack pose, LivingEntity.SwingDescription swing, int side, HumanoidArm arm);
}
