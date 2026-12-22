package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.sugar.Local;
import com.mojang.blaze3d.vertex.PoseStack;
import dev.luciora.client.world.ModelCapture;
import net.minecraft.client.renderer.feature.BlockModelFeatureRenderer;
import net.minecraft.client.renderer.feature.ItemFeatureRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Pseudo;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Pseudo
@Mixin(value = {ItemFeatureRenderer.Submit.class, BlockModelFeatureRenderer.Submit.class},
        targets = {"net.fabricmc.fabric.api.client.renderer.v1.render.submit.ExtendedItemSubmit",
                "net.fabricmc.fabric.api.client.renderer.v1.render.submit.ExtendedBlockModelSubmit"})
abstract class AtlasSubmitMixin {
    // Fabric can supply its own submit overloads. Each record carries the original copied pose through sorting.
    @Inject(method = "<init>", at = @At("RETURN"))
    private void luciora$remember(CallbackInfo ci, @Local(argsOnly = true, ordinal = 0) PoseStack.Pose pose) {
        ModelCapture.submit(pose);
    }
}
