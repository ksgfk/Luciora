package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.vertex.VertexConsumer;
import dev.luciora.client.world.ModelCapture;
import net.minecraft.client.renderer.StagedVertexBuffer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(StagedVertexBuffer.class)
abstract class StagedVertexBufferMixin {
    @Inject(method = "getVertexBuilder", at = @At("RETURN"))
    private void luciora$builder(StagedVertexBuffer.Draw draw, CallbackInfoReturnable<VertexConsumer> result) {
        ModelCapture.builder(result.getReturnValue(), draw);
    }

    @Inject(method = "getExecuteInfo", at = @At("RETURN"))
    private void luciora$bind(StagedVertexBuffer.Draw draw, CallbackInfoReturnable<StagedVertexBuffer.ExecuteInfo> result) {
        ModelCapture.bind(draw, result.getReturnValue());
    }
}
