package dev.luciora.client.mixin.world;

import dev.luciora.client.world.PartMotion;
import net.minecraft.client.renderer.feature.ModelFeatureRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(ModelFeatureRenderer.Submit.class)
abstract class ModelSubmitMixin {
    @Inject(method = "<init>", at = @At("RETURN"))
    private void luciora$associate(CallbackInfo ci) {
        PartMotion.submit(this);
    }
}
