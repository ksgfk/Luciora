package dev.luciora.harness.mixin;

import dev.luciora.harness.benchmark.TerrainTimings;
import net.caffeinemc.mods.sodium.client.gpu.device.batch.MultiDrawBatch;
import net.caffeinemc.mods.sodium.client.gpu.device.batch.VKIndirectDrawBatch;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(VKIndirectDrawBatch.class)
abstract class SodiumBenchmarkIndirectMixin extends MultiDrawBatch {
    @Shadow
    @Final
    private long pCommands;

    @Inject(method = "draw", at = @At("RETURN"), require = 1)
    private void lucioraHarness$drawn(CallbackInfo ci) {
        TerrainTimings.drawn(pCommands, size);
    }
}
