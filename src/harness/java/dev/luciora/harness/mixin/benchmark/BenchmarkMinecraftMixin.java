package dev.luciora.harness.mixin.benchmark;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import dev.luciora.harness.LucioraHarnessBridge;
import dev.luciora.harness.benchmark.BenchmarkSession;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.components.debug.DebugScreenEntryList;
import net.minecraft.client.gui.components.debug.DebugScreenEntry;
import net.minecraft.resources.ResourceKey;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Minecraft.class)
abstract class BenchmarkMinecraftMixin {
    @Inject(method = "run", at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/systems/RenderSystem;pollEvents(Lcom/mojang/blaze3d/platform/SDLEventHandler;)V", shift = At.Shift.AFTER))
    private void lucioraHarness$sampleInput(CallbackInfo callback) {
        BenchmarkSession.afterInputPoll();
    }

    @WrapOperation(
        method = "renderFrame",
        at = @At(
            value = "INVOKE",
            target = "Lnet/minecraft/client/gui/components/debug/DebugScreenEntryList;isCurrentlyEnabled(Lnet/minecraft/resources/ResourceKey;)Z"))
    private boolean
    lucioraHarness$referenceTiming(DebugScreenEntryList entries, ResourceKey<DebugScreenEntry> id, Operation<Boolean> original) {
        return (!LucioraHarnessBridge.isLucioraLoaded() && BenchmarkSession.isActive()) || original.call(entries, id);
    }

    @Inject(method = "renderFrame", at = @At("HEAD"))
    private void lucioraHarness$beforeBenchmarkFrame(CallbackInfo callback) {
        BenchmarkSession.beforeFrame((Minecraft)(Object)this);
    }

    @Inject(method = "renderFrame", at = @At("RETURN"))
    private void lucioraHarness$afterBenchmarkFrame(CallbackInfo callback) {
        if (!LucioraHarnessBridge.isLucioraLoaded() && ((Minecraft)(Object)this).level != null) {
            BenchmarkSession.nativeFrame();
        }
        BenchmarkSession.afterFrame();
    }
}
