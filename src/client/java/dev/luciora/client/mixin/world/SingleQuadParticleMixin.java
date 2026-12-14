package dev.luciora.client.mixin.world;

import dev.luciora.client.terrain.TerrainMaterials;
import dev.luciora.client.world.ParticleOptics;
import net.minecraft.client.particle.SingleQuadParticle;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.ModifyArg;

@Mixin(SingleQuadParticle.class)
abstract class SingleQuadParticleMixin implements ParticleOptics.Carrier {
    @Unique
    private byte luciora$optics;

    @Override
    public void luciora$particleOptics(int kind) {
        luciora$optics = (byte)kind;
    }

    @ModifyArg(method = "extractRotatedQuad(Lnet/minecraft/client/renderer/state/level/QuadParticleRenderState;Lorg/joml/Quaternionf;FFFF)V",
            at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/state/level/QuadParticleRenderState;add(Lnet/minecraft/client/particle/SingleQuadParticle$Layer;FFFFFFFFFFFFII)V"),
            index = 14)
    private int luciora$light(int light) {
        return luciora$optics == 0 || TerrainMaterials.current() == null ? light : ParticleOptics.encode(light, luciora$optics);
    }
}
