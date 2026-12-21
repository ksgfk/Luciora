package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.sugar.Local;
import dev.luciora.client.terrain.sodium.SodiumBuild;
import net.caffeinemc.mods.sodium.client.model.quad.ModelQuadView;
import net.caffeinemc.mods.sodium.client.render.chunk.compile.pipeline.DefaultFluidRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(DefaultFluidRenderer.class)
abstract class SodiumFluidQuadMixin {
    @Inject(method = "writeQuad", at = @At("HEAD"))
    private void luciora$quad(CallbackInfo ci, @Local(argsOnly = true) ModelQuadView quad) {
        SodiumBuild.CURRENT.get().liquid(quad.sodium$getSprite());
    }
}
