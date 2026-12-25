package dev.luciora.harness.mixin;

import dev.luciora.harness.benchmark.Benchmark;
import net.minecraft.client.renderer.entity.EntityRenderDispatcher;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(EntityRenderDispatcher.class)
abstract class EntityBenchmarkMixin {
    @Unique
    private long lucioraHarness$start;

    @Inject(method = "submit", at = @At("HEAD"))
    private void lucioraHarness$begin(CallbackInfo ci) {
        lucioraHarness$start = System.nanoTime();
    }

    @Inject(method = "submit", at = @At("RETURN"))
    private void lucioraHarness$end(CallbackInfo ci) {
        Benchmark.entity(System.nanoTime() - lucioraHarness$start);
    }
}
