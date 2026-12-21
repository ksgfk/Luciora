package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.sugar.Local;
import dev.luciora.client.terrain.sodium.SodiumBuild;
import net.caffeinemc.mods.sodium.fabric.render.FluidRendererImpl;
import net.minecraft.world.level.material.FluidState;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(FluidRendererImpl.class)
abstract class SodiumFluidMixin {
    @Inject(method = "render", at = @At("HEAD"))
    private void luciora$fluid(CallbackInfo ci, @Local(argsOnly = true) FluidState fluid) {
        SodiumBuild.CURRENT.get().fluid(fluid);
    }

    @Inject(method = "render", at = @At("RETURN"))
    private void luciora$leave(CallbackInfo ci) {
        SodiumBuild.CURRENT.get().fluid(null);
    }
}
