package dev.raynium.client.mixin.world;

import com.mojang.blaze3d.systems.RenderSystem;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import net.minecraft.client.renderer.GameRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(GameRenderer.class)
abstract class WorldTransparencyMixin {
    @Inject(method = "useImprovedTransparency", at = @At("RETURN"), cancellable = true)
    private void raynium$worldTransparency(CallbackInfoReturnable<Boolean> result) {
        if (result.getReturnValueZ() && RenderSystem.tryGetDevice() instanceof RayniumGpuDevice device &&
            !device.nativeRenderer().usesVanillaWorld())
            result.setReturnValue(false);
    }
}
