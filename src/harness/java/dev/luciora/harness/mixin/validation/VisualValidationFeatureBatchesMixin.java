package dev.luciora.harness.mixin.validation;

import dev.luciora.harness.validation.VisualValidation;
import java.util.HashMap;
import java.util.LinkedHashMap;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Redirect;

@Mixin(targets = "net.minecraft.client.renderer.feature.phase.SimpleFeatureRenderPhase$FeatureSubmits")
abstract class VisualValidationFeatureBatchesMixin {
    @Redirect(method = "<init>", at = @At(value = "NEW", target = "java/util/HashMap"))
    private HashMap<?, ?> lucioraHarness$allocateBatches() {
        return VisualValidation.stableFeatureBatches() ? new LinkedHashMap<>() : new HashMap<>();
    }
}
