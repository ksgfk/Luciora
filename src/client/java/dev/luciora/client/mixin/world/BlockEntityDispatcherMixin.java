package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.vertex.PoseStack;
import dev.luciora.client.material.MaterialTable;
import dev.luciora.client.world.ModelCapture;
import net.minecraft.client.renderer.SubmitNodeCollector;
import net.minecraft.client.renderer.blockentity.BlockEntityRenderDispatcher;
import net.minecraft.client.renderer.blockentity.state.BlockEntityRenderState;
import net.minecraft.client.renderer.feature.ModelFeatureRenderer;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.world.level.block.entity.BlockEntity;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(BlockEntityRenderDispatcher.class)
abstract class BlockEntityDispatcherMixin {
    @Inject(method = "tryExtractRenderState", at = @At("RETURN"))
    private void luciora$extract(BlockEntity entity, float tick, ModelFeatureRenderer.CrumblingOverlay breaking,
                                boolean global, CallbackInfoReturnable<BlockEntityRenderState> result) {
        if (result.getReturnValue() instanceof ModelCapture.Owner state) {
            state.luciora$owner(ModelCapture.blockKey(entity.getBlockPos().asLong()),
                    MaterialTable.current().forBlock(entity.getBlockState()));
        }
    }

    @Inject(method = "submit", at = @At("HEAD"))
    private void luciora$push(BlockEntityRenderState state, PoseStack pose, SubmitNodeCollector output,
                              CameraRenderState camera, CallbackInfo ci) {
        ModelCapture.push((ModelCapture.Owner) state);
    }

    @Inject(method = "submit", at = @At("RETURN"))
    private void luciora$pop(CallbackInfo ci) {
        ModelCapture.pop();
    }
}
