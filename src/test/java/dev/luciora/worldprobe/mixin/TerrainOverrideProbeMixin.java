package dev.luciora.worldprobe.mixin;

import dev.luciora.client.renderpearl.CommandTape;
import dev.luciora.worldprobe.WorldIntegrationProbe;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(value = CommandTape.class, remap = false)
abstract class TerrainOverrideProbeMixin {
    @Inject(method = "markTerrainOverride", at = @At("HEAD"))
    private void lucioraProbe$logicalDrawIds(CommandTape.TerrainView view, int stage, boolean logicalIds, boolean overridden, CallbackInfo ci) {
        WorldIntegrationProbe.terrainOverride(overridden && logicalIds);
    }
}
