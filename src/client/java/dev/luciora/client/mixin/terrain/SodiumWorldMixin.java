package dev.luciora.client.mixin.terrain;

import dev.luciora.client.WorldScene;
import net.caffeinemc.mods.sodium.client.render.SodiumWorldRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(SodiumWorldRenderer.class)
abstract class SodiumWorldMixin {
    @Inject(method = "prepareChunkRendering", at = @At("RETURN"))
    private void luciora$extract(CallbackInfo ci) {
        WorldScene.extract();
    }
}
