package dev.luciora.client.mixin.world;

import dev.luciora.client.world.ModelCapture;
import net.minecraft.client.renderer.feature.ModelFeatureRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(ModelFeatureRenderer.class)
abstract class ModelFeatureMixin {
    @Inject(method = "prepareModel", at = @At("HEAD"))
    private void luciora$owner(ModelFeatureRenderer.Submit<?> submit, CallbackInfo ci) {
        ModelCapture.prepare(submit.pose());
    }

    @Inject(method = "prepareModel", at = @At("RETURN"))
    private void luciora$clear(CallbackInfo ci) {
        ModelCapture.prepare(null);
    }
}
