package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.ModifyReturnValue;
import dev.luciora.client.terrain.TerrainMaterials;
import dev.luciora.client.world.ParticleOptics;
import net.minecraft.client.particle.Particle;
import net.minecraft.client.particle.ParticleEngine;
import net.minecraft.core.particles.ParticleOptions;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(ParticleEngine.class)
abstract class ParticleEngineMixin {
    @ModifyReturnValue(method = "makeParticle", at = @At("RETURN"))
    private Particle luciora$identify(Particle particle, ParticleOptions options, double x, double y, double z, double dx, double dy, double dz) {
        if (TerrainMaterials.current() != null && particle instanceof ParticleOptics.Carrier carrier)
            carrier.luciora$particleOptics(ParticleOptics.classify(options.getType()));
        return particle;
    }
}
