package dev.luciora.client.mixin.terrain;

import com.mojang.blaze3d.vertex.QuadInstance;
import dev.luciora.client.terrain.TerrainMaterials;
import dev.luciora.diagnostics.ExtractionProfile;
import net.minecraft.client.renderer.block.BlockAndTintGetter;
import net.minecraft.client.renderer.block.BlockModelLighter;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.core.BlockPos;
import net.minecraft.world.level.block.state.BlockState;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(BlockModelLighter.class)
abstract class BlockModelLighterMixin {
    // At this point all four channels are remapped and quantized, before any directional scaling.
    @Inject(method = "prepareQuadAmbientOcclusion", at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/vertex/QuadInstance;scaleBrightness(F)V"))
    private void luciora$smooth(BlockAndTintGetter level, BlockState state, BlockPos pos, BakedQuad quad, QuadInstance instance, CallbackInfo ci) {
        if (ExtractionProfile.current().pureVoxelAo()) {
            TerrainMaterials.smooth(instance);
        }
    }

    @Inject(method = "prepareQuadFlat", at = @At("RETURN"))
    private void luciora$flat(CallbackInfo ci) {
        if (ExtractionProfile.current().pureVoxelAo()) {
            TerrainMaterials.flat();
        }
    }
}
