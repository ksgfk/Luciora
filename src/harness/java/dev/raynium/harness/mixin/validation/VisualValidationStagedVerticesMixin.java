package dev.raynium.harness.mixin.validation;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.llamalad7.mixinextras.sugar.Local;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import dev.raynium.harness.validation.VisualValidation;
import net.minecraft.client.renderer.StagedVertexBuffer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(StagedVertexBuffer.class)
abstract class VisualValidationStagedVerticesMixin {
    @WrapOperation(method = "upload", at = @At(value = "INVOKE", target = "Lnet/minecraft/util/Mth;roundToward(II)I", ordinal = 0))
    private int rayniumHarness$alignDebugLineVertices(int offset, int stride, Operation<Integer> original, @Local StagedVertexBuffer.Draw draw) {
        if (VisualValidation.settlingDebugLines() && ((VisualValidationStagedDrawAccessor)draw).rayniumHarness$primitiveTopology() == PrimitiveTopology.LINES) {
            // Line expansion uses the vertex index parity to pick a side.
            return original.call(offset, stride * 2);
        }
        return original.call(offset, stride);
    }
}
