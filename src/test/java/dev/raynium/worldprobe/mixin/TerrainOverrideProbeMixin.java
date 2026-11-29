package dev.raynium.worldprobe.mixin;

import dev.raynium.client.renderpearl.CommandTape;
import dev.raynium.worldprobe.WorldIntegrationProbe;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(value = CommandTape.class, remap = false)
abstract class TerrainOverrideProbeMixin {
    @Inject(method = "markTerrainOverride", at = @At("HEAD"))
    private void rayniumProbe$logicalDrawIds(CommandTape.TerrainView view, int stage, boolean logicalIds, CallbackInfo ci) {
        WorldIntegrationProbe.terrainOverride(logicalIds);
    }
}
