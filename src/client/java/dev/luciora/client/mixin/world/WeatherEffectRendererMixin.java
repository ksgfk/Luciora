package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import dev.luciora.client.terrain.TerrainMaterials;
import dev.luciora.client.world.ParticleOptics;
import net.minecraft.client.renderer.WeatherEffectRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(WeatherEffectRenderer.class)
abstract class WeatherEffectRendererMixin {
    // Each column can have a different precipitation type, even within a single draw queue.
    @ModifyExpressionValue(method = "createSnowColumnInstance",
            at = @At(value = "INVOKE", target = "Lnet/minecraft/util/LightCoordsUtil;pack(II)I"))
    private int luciora$snowColumn(int light) {
        return TerrainMaterials.current() == null ? light : ParticleOptics.encode(light, ParticleOptics.SNOW_COLUMN);
    }
}
