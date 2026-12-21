package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.llamalad7.mixinextras.sugar.Local;
import dev.luciora.client.terrain.sodium.SodiumBuild;
import net.caffeinemc.mods.sodium.client.model.light.smooth.SmoothLightPipeline;
import net.minecraft.core.Direction;
import org.joml.Vector3f;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(SmoothLightPipeline.class)
abstract class SodiumSmoothLightMixin {
    @Shadow @Final private Vector3f vertexNormal;

    @Inject(method = "applyAmbientLighting", at = @At("HEAD"))
    private void luciora$unshaded(float[] brightness, Direction face, Direction override, CallbackInfo ci) {
        if (SodiumBuild.CURRENT.isBound()) {
            SodiumBuild.CURRENT.get().smooth(brightness);
        }
    }

    // Accumulate the same normal-weighted blend before each axis gets its cardinal factor.
    @ModifyExpressionValue(method = "applyIrregularFace", require = 3, at = @At(value = "INVOKE",
            target = "Lnet/caffeinemc/mods/sodium/client/model/light/smooth/AoFaceData;getBlendedShade([F)F"))
    private float luciora$axis(float shade, @Local(ordinal = 0) int vertex, @Local(ordinal = 1) Direction face) {
        if (SodiumBuild.CURRENT.isBound()) {
            float component = switch (face.getAxis()) {
                case X -> vertexNormal.x;
                case Y -> vertexNormal.y;
                case Z -> vertexNormal.z;
            };
            SodiumBuild.CURRENT.get().irregular(vertex, component, shade);
        }
        return shade;
    }

    @Inject(method = "applyIrregularFace", at = @At("RETURN"))
    private void luciora$irregular(CallbackInfo ci) {
        if (SodiumBuild.CURRENT.isBound()) {
            SodiumBuild.CURRENT.get().finishIrregular();
        }
    }
}
