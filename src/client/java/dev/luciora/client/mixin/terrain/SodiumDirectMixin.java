package dev.luciora.client.mixin.terrain;

import com.mojang.blaze3d.vertex.QuadInstance;
import dev.luciora.client.terrain.sodium.SodiumBuild;
import net.caffeinemc.mods.sodium.client.render.chunk.compile.buffers.ChunkVertexConsumer;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(ChunkVertexConsumer.class)
abstract class SodiumDirectMixin {
    @Inject(method = "addQuad", at = @At("HEAD"))
    private void luciora$block(float x, float y, float z, BakedQuad quad, QuadInstance instance, CallbackInfo ci) {
        int brightness = 0;
        for (int i = 0; i < 4; i++) {
            brightness |= (instance.getBrightness(i) & 255) << (i * 8);
        }
        SodiumBuild.CURRENT.get().direct(x, y, z, quad, brightness, false);
    }

    @Inject(method = "addFluidQuad", at = @At("HEAD"))
    private void luciora$fluid(float x, float y, float z, BakedQuad quad, int color, int brightness, int light, CallbackInfo ci) {
        SodiumBuild.CURRENT.get().direct(x, y, z, quad, brightness, true);
    }

    @Inject(method = "put", at = @At("HEAD"))
    private void luciora$put(ChunkSectionLayer layer, float x, float y, float z, BakedQuad quad,
                             int color, int brightness, int light, CallbackInfo ci) {
        SodiumBuild.CURRENT.get().direct(x, y, z, quad, brightness, true);
    }
}
