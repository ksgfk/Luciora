package dev.luciora.harness.mixin;

import dev.luciora.harness.benchmark.Benchmark;
import net.minecraft.client.Minecraft;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Minecraft.class)
abstract class BenchmarkFrameMixin {
    @Inject(method = "runTick", at = @At("RETURN"), require = 1)
    private void lucioraHarness$frame(CallbackInfo ci) {
        Benchmark.frame((Minecraft) (Object) this);
    }
}
