package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import dev.luciora.client.material.MaterialTable;
import dev.luciora.client.world.ModelCapture;
import net.fabricmc.fabric.api.client.renderer.v1.render.submit.ExtendedBlockModelSubmit;
import net.fabricmc.fabric.api.client.renderer.v1.render.submit.ExtendedItemSubmit;
import net.minecraft.client.renderer.feature.BlockModelFeatureRenderer;
import net.minecraft.client.renderer.feature.ItemFeatureRenderer;
import net.minecraft.client.renderer.feature.MovingBlockFeatureRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Pseudo;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Pseudo
@Mixin(value = {ItemFeatureRenderer.class, BlockModelFeatureRenderer.class, MovingBlockFeatureRenderer.class},
        targets = {"net.fabricmc.fabric.impl.client.indigo.renderer.render.ExtendedBlockModelFeatureRenderer",
                "net.fabricmc.fabric.impl.client.indigo.renderer.render.ExtendedItemFeatureRenderer",
                "net.caffeinemc.mods.sodium.client.render.frapi.render.ExtendedBlockModelFeatureRenderer",
                "net.caffeinemc.mods.sodium.client.render.frapi.render.ExtendedItemFeatureRenderer"})
abstract class AtlasFeatureMixin {
    // The first iterator visits submits in their final sorted order, before any builder is acquired.
    @ModifyExpressionValue(method = "buildGroup", at = @At(value = "INVOKE",
            target = "Ljava/util/Iterator;next()Ljava/lang/Object;", ordinal = 0))
    private Object luciora$prepare(Object submit) {
        switch (submit) {
            case ItemFeatureRenderer.Submit item -> ModelCapture.prepare(item.pose());
            case BlockModelFeatureRenderer.Submit block -> ModelCapture.prepare(block.pose());
            case ExtendedBlockModelSubmit block -> ModelCapture.prepare(block.pose());
            case ExtendedItemSubmit item -> ModelCapture.prepare(item.pose());
            case MovingBlockFeatureRenderer.Submit moving ->
                    ModelCapture.movingBlock(MaterialTable.current().forBlock(moving.movingBlockRenderState().blockState));
            default -> ModelCapture.prepare(null);
        }
        return submit;
    }

    @Inject(method = "buildGroup", at = @At("RETURN"))
    private void luciora$clear(CallbackInfo ci) {
        ModelCapture.prepare(null);
    }
}
