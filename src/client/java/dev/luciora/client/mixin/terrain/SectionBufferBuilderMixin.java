package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.mojang.blaze3d.vertex.ByteBufferBuilder;
import com.mojang.blaze3d.vertex.SectionBufferBuilder;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import dev.luciora.client.terrain.FaceBuckets;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(SectionBufferBuilder.class)
abstract class SectionBufferBuilderMixin {
    @Inject(method = "<init>", at = @At("RETURN"))
    private void luciora$verifyLayout(ByteBufferBuilder buffer, PrimitiveTopology topology, ChunkSectionLayer layer, CallbackInfo ci) {
        if (layer.vertexBufferFaceSize() != 32 || layer.vertexBufferBakedFaceSize() != 128) {
            throw new IllegalStateException("Unsupported terrain vertex layout");
        }
    }

    @ModifyExpressionValue(method = "addQuad(Lnet/minecraft/client/resources/model/geometry/BakedQuad;FFFIIJ)V",
            at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/vertex/ByteBufferBuilder;reserve(I)J"))
    private long luciora$initialize(long pointer) {
        return FaceBuckets.initialize(pointer);
    }
}
