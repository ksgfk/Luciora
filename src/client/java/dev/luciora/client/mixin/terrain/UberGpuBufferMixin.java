package dev.luciora.client.mixin.terrain;

import com.mojang.blaze3d.vertex.UberGpuBuffer;
import dev.luciora.client.terrain.SectionGeometry;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(UberGpuBuffer.class)
abstract class UberGpuBufferMixin<T> {
    @Inject(method = "freeAllocation", at = @At("HEAD"))
    @SuppressWarnings("unchecked")
    private void luciora$free(T key, CallbackInfo ci) {
        var buffer = (UberGpuBuffer<T>) (Object) this;
        var allocation = buffer.getAllocation(key);
        if (allocation != null) {
            var heap = buffer.getGpuBuffer(allocation);
            long offset = allocation.getOffsetFromHeap();
            // A worker can retire a mesh after extraction. The snapshot still owns its read
            // range until World ends. Reuse is checked at the actual GPU copy or mapping.
            if (key instanceof SectionGeometry.Carrier carrier && carrier.luciora$geometry() != null) {
                carrier.luciora$geometry().freed(heap, offset);
            }
        }
    }
}
