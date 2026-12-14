package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import dev.luciora.client.terrain.ShadowSections;
import net.minecraft.client.renderer.entity.EntityRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(EntityRenderer.class)
abstract class EntityRendererMixin {
    @ModifyExpressionValue(method = "extractShadow", at = @At(value = "INVOKE", target = "Ljava/lang/Boolean;booleanValue()Z"))
    private boolean luciora$blobShadow(boolean enabled) {
        return enabled && !ShadowSections.extractingActors();
    }
}
