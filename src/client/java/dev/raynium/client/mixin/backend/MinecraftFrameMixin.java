package dev.raynium.client.mixin.backend;

import com.llamalad7.mixinextras.injector.v2.WrapWithCondition;
import com.mojang.blaze3d.platform.FramerateLimitTracker.FramerateThrottleReason;
import com.mojang.blaze3d.systems.RenderSystem;
import dev.raynium.bridge.NativeRenderer.LatencyMarker;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import dev.raynium.client.terrain.TerrainCapture;
import dev.raynium.diagnostics.ClientFrameEvent;
import net.minecraft.client.Minecraft;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Minecraft.class)
abstract class MinecraftFrameMixin {
    @Unique
    private ClientFrameEvent raynium$frameEvent;

    @Inject(method = "run", at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/systems/RenderSystem;pollEvents(Lcom/mojang/blaze3d/platform/SDLEventHandler;)V"))
    private void raynium$paceBeforeInput(CallbackInfo callback) {
        if (RenderSystem.tryGetDevice() instanceof RayniumGpuDevice device) {
            if (!device.presentationLatency().usesReflex()) {
                device.paceBeforeInput();
                return;
            }
            var tracker = ((Minecraft)(Object)this).getFramerateLimitTracker();
            device.paceBeforeInput(tracker.getFramerateLimit(), tracker.getThrottleReason() != FramerateThrottleReason.NONE);
        }
    }

    @Inject(method = "run", at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/systems/RenderSystem;pollEvents(Lcom/mojang/blaze3d/platform/SDLEventHandler;)V", shift = At.Shift.AFTER))
    private void raynium$inputSample(CallbackInfo callback) {
        if (RenderSystem.tryGetDevice() instanceof RayniumGpuDevice device)
            device.markLatency(LatencyMarker.INPUT_SAMPLE);
    }

    @WrapWithCondition(method = "renderFrame", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/FramerateLimiter;limitDisplayFPS(I)V"))
    private boolean raynium$useVanillaLimiter(int fps) {
        return !(RenderSystem.tryGetDevice() instanceof RayniumGpuDevice device) || !device.reflexSlept();
    }

    @Inject(method = "renderFrame", at = @At("HEAD"))
    private void raynium$beginFrame(CallbackInfo callback) {
        var client = (Minecraft)(Object)this;
        if (TerrainCapture.active() && TerrainCapture.beginFrame() && RenderSystem.tryGetDevice() instanceof RayniumGpuDevice device) {
            device.drainClosedTerrain();
        }
        raynium$frameEvent = ClientFrameEvent.start(client.level != null);
    }

    @Inject(method = "renderFrame", at = @At("RETURN"))
    private void raynium$endFrame(CallbackInfo callback) {
        if (RenderSystem.tryGetDevice() instanceof RayniumGpuDevice device)
            device.markLatency(LatencyMarker.SIMULATION_END);
        if (raynium$frameEvent != null) {
            raynium$frameEvent.commit();
            raynium$frameEvent = null;
        }
    }
}
