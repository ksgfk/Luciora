package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.mojang.blaze3d.vertex.ByteBufferBuilder;
import com.mojang.blaze3d.vertex.SectionBufferBuilder;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import dev.luciora.client.terrain.TerrainMaterials;
import net.fabricmc.fabric.api.client.renderer.v1.mesh.QuadView;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(value = SectionBufferBuilder.class, priority = 1100)
abstract class SectionBufferBuilderMixin {
    @Inject(method = "<init>", at = @At("RETURN"))
    private void luciora$verifyLayout(ByteBufferBuilder buffer, PrimitiveTopology topology, ChunkSectionLayer layer, CallbackInfo ci) {
        if (layer.vertexBufferFaceSize() != 32 || layer.vertexBufferBakedFaceSize() != 128) {
            throw new IllegalStateException("Unsupported terrain vertex layout");
        }
    }

    @ModifyExpressionValue(method = "addQuad(Lnet/minecraft/client/resources/model/geometry/BakedQuad;FFFIIJ)V",
            at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/vertex/ByteBufferBuilder;reserve(I)J"))
    private long luciora$initialize(long pointer, BakedQuad quad, float x, float y, float z, int color, int brightness, long light) {
        return TerrainMaterials.face(pointer, brightness, quad);
    }

    // Indigo adds a second private writer when it is the active Fabric renderer.
    @ModifyExpressionValue(method = "addQuad(Lnet/fabricmc/fabric/api/client/renderer/v1/mesh/QuadView;FFFIIJ)V",
            at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/vertex/ByteBufferBuilder;reserve(I)J"), require = 0)
    private long luciora$fabric(long pointer, QuadView quad, float x, float y, float z, int color, int brightness, long light) {
        return TerrainMaterials.face(pointer, brightness, quad);
    }
}
