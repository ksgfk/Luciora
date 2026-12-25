package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.vertex.VertexConsumer;
import dev.luciora.client.world.ModelCapture;

import java.util.Map;

import net.minecraft.client.particle.SingleQuadParticle;
import net.minecraft.client.renderer.state.level.QuadParticleRenderState;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(QuadParticleRenderState.class)
abstract class ParticleLayerMixin {
    @Shadow
    @Final
    private Map<SingleQuadParticle.Layer, ParticleStorageAccessor> particles;

    @Inject(method = "buildLayer", at = @At("RETURN"))
    private void luciora$layer(SingleQuadParticle.Layer layer, VertexConsumer builder, CallbackInfo ci) {
        ModelCapture.particles(builder, particles.get(layer));
    }
}
