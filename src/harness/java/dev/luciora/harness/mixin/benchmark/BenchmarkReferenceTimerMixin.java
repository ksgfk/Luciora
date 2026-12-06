package dev.luciora.harness.mixin.benchmark;

import com.mojang.blaze3d.systems.TimerQuery;
import dev.luciora.harness.benchmark.BenchmarkSession;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(TimerQuery.class)
abstract class BenchmarkReferenceTimerMixin {
    @Shadow
    private TimerQuery.Status status;
    @Shadow
    private int currentRotationIndex;
    @Shadow
    @Final
    private long[] results;
    @Unique
    private final boolean[] lucioraHarness$measured = new boolean[3];
    @Unique
    private boolean lucioraHarness$pending;
    @Inject(method = "beginProfile", at = @At("RETURN"))
    private void lucioraHarness$started(CallbackInfo callback) {
        lucioraHarness$measured[currentRotationIndex] = BenchmarkSession.isMeasuring();
    }
    @Inject(method = "getStatus", at = @At("HEAD"))
    private void lucioraHarness$polling(CallbackInfoReturnable<TimerQuery.Status> callback) {
        lucioraHarness$pending = status == TimerQuery.Status.AWAITING_VALUES;
    }
    @Inject(method = "getStatus", at = @At("RETURN"))
    private void lucioraHarness$completed(CallbackInfoReturnable<TimerQuery.Status> callback) {
        if (lucioraHarness$pending && status == TimerQuery.Status.NOT_RECORDING && lucioraHarness$measured[currentRotationIndex])
            BenchmarkSession.referenceGpuSample(results[currentRotationIndex]);
    }
}
