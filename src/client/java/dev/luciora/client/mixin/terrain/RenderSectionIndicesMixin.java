package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.blaze3d.vertex.UberGpuBuffer;
import dev.luciora.client.terrain.PayloadOwner;
import dev.luciora.client.terrain.TerrainCapture;
import java.nio.ByteBuffer;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.CompiledSectionMesh;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(SectionRenderDispatcher.RenderSection.class)
abstract class RenderSectionIndicesMixin {
    @WrapOperation(method = "addSectionBuffersToUberBuffer", at = @At(value = "INVOKE",
                                                                      target = "Lcom/mojang/blaze3d/vertex/UberGpuBuffer;addAllocation(Ljava/lang/Object;Lcom/mojang/blaze3d/vertex/UberGpuBuffer$UploadCallback;Ljava/nio/ByteBuffer;)Z", ordinal = 1))
    private boolean
    luciora$indices(UberGpuBuffer<?> buffer, Object allocationKey, UberGpuBuffer.UploadCallback<CompiledSectionMesh> callback,
                    ByteBuffer source, Operation<Boolean> original, ChunkSectionLayer layer, CompiledSectionMesh mesh, ByteBuffer vertices, ByteBuffer indices) {
        var section = ((PayloadOwner)(Object)mesh).luciora$payload();
        if (!TerrainCapture.active() || layer != ChunkSectionLayer.TRANSLUCENT || section == null || section.epoch != TerrainCapture.epoch())
            return original.call(buffer, allocationKey, callback, source);
        var payload = section.layers[2];
        var snapshot = payload.copyIndices(source, mesh.getSectionDraw(layer).indexType().bytes);
        UberGpuBuffer.UploadCallback<CompiledSectionMesh> adopted = value -> {
            if (TerrainCapture.active() && section.epoch == TerrainCapture.epoch() && ((PayloadOwner)(Object)value).luciora$payload() == section) {
                payload.replaceIndices(snapshot);
                TerrainCapture.recordDirtyIndices(section);
            } else {
                snapshot.releaseBuffer();
            }
            callback.bufferHasBeenUploaded(value);
        };
        try {
            return original.call(buffer, allocationKey, adopted, source);
        } catch (RuntimeException | Error failure) {
            if (payload.indices != snapshot)
                snapshot.releaseBuffer();
            throw failure;
        }
    }
}
