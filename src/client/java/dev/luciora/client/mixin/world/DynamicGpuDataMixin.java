package dev.luciora.client.mixin.world;

import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import dev.luciora.client.world.Transforms;
import net.minecraft.client.renderer.DynamicGpuData;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(DynamicGpuData.class)
abstract class DynamicGpuDataMixin {
    @Inject(method = "writeTransform(Lnet/minecraft/client/renderer/DynamicGpuData$Transform;)Lcom/mojang/renderpearl/api/buffers/GpuBufferSlice;",
            at = @At("RETURN"))
    private void luciora$transform(DynamicGpuData.Transform value, CallbackInfoReturnable<GpuBufferSlice> result) {
        Transforms.put(result.getReturnValue(), value);
    }

    @Inject(method = "writeTransforms", at = @At("RETURN"))
    private void luciora$batch(DynamicGpuData.Transform[] values, CallbackInfoReturnable<GpuBufferSlice[]> result) {
        for (int i = 0; i < values.length; i++) {
            Transforms.put(result.getReturnValue()[i], values[i]);
        }
    }

    @Inject(method = "reset", at = @At("HEAD"))
    private void luciora$reset(CallbackInfo ci) {
        Transforms.clear();
    }
}
