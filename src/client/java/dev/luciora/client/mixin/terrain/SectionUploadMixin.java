package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.blaze3d.vertex.StagingBuffer;
import com.mojang.blaze3d.vertex.UberGpuBuffer;
import com.mojang.renderpearl.api.device.GpuDevice;
import dev.luciora.client.terrain.NoopTerrainStagingBuffer;
import dev.luciora.client.terrain.TerrainCapture;
import dev.luciora.client.terrain.TerrainDrain;
import java.util.Map;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(SectionRenderDispatcher.class)
abstract class SectionUploadMixin implements TerrainDrain.Dispatcher {
    @Shadow
    @Final
    private Map<ChunkSectionLayer, SectionRenderDispatcher.SectionUberBuffers> chunkUberBuffers;

    @Inject(method = "<init>", at = @At("RETURN"))
    private void luciora$trackVertexAddresses(CallbackInfo ci) {
        if (TerrainCapture.active())
            luciora$resetVertexAddresses();
    }

    @Override
    public void luciora$resetVertexAddresses() {
        chunkUberBuffers.forEach((layer, buffers) -> ((TerrainDrain)buffers.vertexBuffer()).luciora$trackVertices(layer.ordinal()));
    }

    @WrapOperation(method = "<init>", at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/vertex/StagingBuffer;create(Ljava/lang/String;Lcom/mojang/renderpearl/api/device/GpuDevice;I)Lcom/mojang/blaze3d/vertex/StagingBuffer;"))
    private StagingBuffer luciora$stagingBuffer(String name, GpuDevice device, int size, Operation<StagingBuffer> original) {
        if (TerrainCapture.active())
            return new NoopTerrainStagingBuffer();
        return original.call(name, device, size);
    }

    @WrapOperation(method = "uploadTerrainBuffersToGpu", at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/vertex/UberGpuBuffer;uploadStagedAllocations(Lcom/mojang/renderpearl/api/device/GpuDevice;Lcom/mojang/blaze3d/vertex/StagingBuffer$Uploader;)Z"))
    private boolean luciora$drain(UberGpuBuffer<?> buffer, GpuDevice device, StagingBuffer.Uploader uploader, Operation<Boolean> original) {
        if (!TerrainCapture.active())
            return original.call(buffer, device, uploader);
        return ((TerrainDrain)buffer).luciora$drain(uploader);
    }
}
