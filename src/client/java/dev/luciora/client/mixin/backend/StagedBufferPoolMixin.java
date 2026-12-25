package dev.luciora.client.mixin.backend;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.device.GpuDevice;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.rhi.NativeBuffer;

import java.util.function.Supplier;

import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(targets = "net.minecraft.client.renderer.StagedVertexBuffer$GpuBufferPool")
abstract class StagedBufferPoolMixin {
    @WrapOperation(method = "acquire", at = @At(value = "INVOKE", target = "Lcom/mojang/renderpearl/api/device/GpuDevice;createBuffer(Ljava/util/function/Supplier;IJ)Lcom/mojang/renderpearl/api/buffers/GpuBuffer;"))
    private GpuBuffer luciora$allocate(GpuDevice device, Supplier<String> label, int usage, long size, Operation<GpuBuffer> original) {
        if (device instanceof LucioraGpuDevice luciora)
            return luciora.createFenceRotatedBuffer(usage, size, NativeBuffer.WriteSource.STAGED_VERTEX);
        return original.call(device, label, usage, size);
    }
}
