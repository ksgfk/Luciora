package dev.luciora.harness.mixin;

import dev.luciora.harness.benchmark.Benchmark;
import net.minecraft.client.model.geom.ModelPart;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(ModelPart.class)
abstract class ModelBenchmarkMixin {
    @Unique
    private long lucioraHarness$start;

    @Inject(method = "compile", at = @At("HEAD"))
    private void lucioraHarness$begin(CallbackInfo ci) {
        lucioraHarness$start = System.nanoTime();
    }

    @Inject(method = "compile", at = @At("RETURN"))
    private void lucioraHarness$end(CallbackInfo ci) {
        Benchmark.model(System.nanoTime() - lucioraHarness$start);
    }
}
