package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.mojang.blaze3d.systems.RenderSystem;
import dev.luciora.client.pipeline.WorldEnvironment;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import net.minecraft.client.Camera;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.material.FogType;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Slice;

@Mixin(Camera.class)
abstract class WaterCameraMixin {
    @Shadow
    private Level level;

    // The world and HUD share this factor. Keep the game's death and lava modifiers.
    @ModifyExpressionValue(method = "modifyFovBasedOnDeathOrFluid",
        slice = @Slice(from = @At(value = "INVOKE", target = "Lnet/minecraft/client/Camera;getFogType()Lnet/minecraft/world/level/material/FogType;")),
        at = @At(value = "INVOKE", target = "Lnet/minecraft/util/Mth;lerp(FFF)F"))
    private float luciora$immersedFov(float scale) {
        Camera camera = (Camera)(Object)this;
        if (scale != 1 && camera.getFogType() == FogType.WATER && level instanceof ClientLevel client
                && RenderSystem.getDevice() instanceof LucioraGpuDevice device && device.supportsHdrPipeline())
            return WorldEnvironment.immersedFov(client, camera, scale);
        return scale;
    }
}
