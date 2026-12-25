package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.blaze3d.vertex.VertexSorting;
import dev.luciora.client.terrain.GpuWorldScene;
import dev.luciora.client.terrain.SectionGeometry;
import dev.luciora.client.terrain.TerrainMaterials;
import net.minecraft.client.renderer.SectionBufferBuilderPack;
import net.minecraft.client.renderer.block.BlockAndTintGetter;
import net.minecraft.client.renderer.block.FluidRenderer;
import net.minecraft.client.renderer.chunk.RenderSectionRegion;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import net.minecraft.core.BlockPos;
import net.minecraft.core.SectionPos;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.material.FluidState;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(SectionCompiler.class)
abstract class SectionCompilerMixin {
    @WrapMethod(method = "compile")
    private SectionCompiler.Results luciora$scope(SectionPos pos, RenderSectionRegion region, VertexSorting sorting, SectionBufferBuilderPack buffers, Operation<SectionCompiler.Results> original) {
        if (!TerrainMaterials.enabled()) {
            return original.call(pos, region, sorting, buffers);
        }
        try (var scope = new TerrainMaterials(region.cardinalLighting())) {
            return original.call(pos, region, sorting, buffers);
        }
    }

    // Bind before the renderer call so Fabric's alternative block renderer inherits the same state.
    @ModifyExpressionValue(method = "compile", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/chunk/RenderSectionRegion;getBlockState(Lnet/minecraft/core/BlockPos;)Lnet/minecraft/world/level/block/state/BlockState;"))
    private BlockState luciora$block(BlockState state) {
        var scope = TerrainMaterials.current();
        if (scope != null && scope.trackMaterials) {
            scope.block(scope.table.forBlock(state));
        }
        return state;
    }

    @WrapOperation(method = "compile", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/block/FluidRenderer;tesselate(Lnet/minecraft/client/renderer/block/BlockAndTintGetter;Lnet/minecraft/core/BlockPos;Lnet/minecraft/client/renderer/block/FluidRenderer$Output;Lnet/minecraft/world/level/block/state/BlockState;Lnet/minecraft/world/level/material/FluidState;)V"))
    private void luciora$fluid(FluidRenderer renderer, BlockAndTintGetter level, BlockPos pos, FluidRenderer.Output output, BlockState block, FluidState fluid, Operation<Void> original) {
        var scope = TerrainMaterials.current();
        if (scope == null || !scope.trackMaterials) {
            original.call(renderer, level, pos, output, block, fluid);
            return;
        }
        int previous = scope.fluid(scope.table.forFluid(fluid));
        try {
            original.call(renderer, level, pos, output, block, fluid);
        } finally {
            scope.block(previous);
        }
    }

    @Inject(method = "compile", at = @At("RETURN"))
    private void luciora$compile(CallbackInfoReturnable<SectionCompiler.Results> callback) {
        var result = callback.getReturnValue();
        if (!result.renderedLayers.isEmpty()) {
            var geometry = GpuWorldScene.current() != null ? SectionGeometry.deferred(result) : SectionGeometry.compile(result);
            ((SectionGeometry.Result) (Object) result).luciora$setGeometry(geometry);
        }
    }
}
