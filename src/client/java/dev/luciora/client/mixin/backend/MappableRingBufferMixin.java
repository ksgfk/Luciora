package dev.luciora.client.mixin.backend;

import java.util.function.Supplier;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.device.GpuDevice;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.rhi.NativeBuffer;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Constant;
import org.spongepowered.asm.mixin.injection.ModifyConstant;

@Mixin(targets = "net.minecraft.client.renderer.MappableRingBuffer")
abstract class MappableRingBufferMixin {
    @Shadow @Final private GpuBuffer[] buffers;

    // The async recording worker can own a pending packet in addition to GPU-resident slots.
    // Readback rings keep their original result latency and every reuse still checks its fence.
    @ModifyConstant(method = "<init>", constant = @Constant(intValue = 3), require = 3, allow = 3)
    private static int luciora$writeSlots(int count, Supplier<String> label, int usage, int size) {
        return (usage & GpuBuffer.USAGE_MAP_READ) == 0 && RenderSystem.tryGetDevice() instanceof LucioraGpuDevice
                ? count + 1 : count;
    }

    @ModifyConstant(method = {"rotate", "close"}, constant = @Constant(intValue = 3), require = 2, allow = 2)
    private int luciora$slotCount(int count) {
        return buffers.length;
    }

    @WrapOperation(method = "<init>", at = @At(value = "INVOKE", target = "Lcom/mojang/renderpearl/api/device/GpuDevice;createBuffer(Ljava/util/function/Supplier;IJ)Lcom/mojang/renderpearl/api/buffers/GpuBuffer;"))
    private GpuBuffer luciora$allocate(GpuDevice device, Supplier<String> label, int usage, long size, Operation<GpuBuffer> original) {
        if (device instanceof LucioraGpuDevice luciora)
            return luciora.createFenceRotatedBuffer(usage, size, NativeBuffer.WriteSource.MAPPABLE_RING);
        return original.call(device, label, usage, size);
    }
}
