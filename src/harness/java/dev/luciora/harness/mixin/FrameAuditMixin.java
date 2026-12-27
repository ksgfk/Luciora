package dev.luciora.harness.mixin;

import dev.luciora.harness.DrawAudit;
import dev.luciora.harness.HarnessMode;
import dev.luciora.harness.ProbeStats;
import dev.luciora.harness.TerrainRegressionProbe;
import dev.luciora.harness.TranslucencyProbe;
import net.minecraft.client.renderer.GameRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(GameRenderer.class)
abstract class FrameAuditMixin {
    @Inject(method = "render", at = @At("HEAD"))
    private void lucioraHarness$translucency(CallbackInfo ci) {
        if (HarnessMode.NATIVE && Boolean.getBoolean("luciora.harness.translucency")) {
            TranslucencyProbe.beforeRender((GameRenderer) (Object) this);
        }
    }

    @Inject(method = "renderLevel", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/LevelRenderer;render(Lcom/mojang/blaze3d/resource/GraphicsResourceAllocator;ZLnet/minecraft/client/renderer/state/level/CameraRenderState;Lcom/mojang/renderpearl/api/buffers/GpuBufferSlice;Z)V"))
    private void lucioraHarness$begin(CallbackInfo ci) {
        if (Boolean.getBoolean("luciora.harness.terrainRegression")) {
            TerrainRegressionProbe.beforeRenderLevel(((GameRenderer) (Object) this).gameRenderState().levelRenderState);
        }
        if (Boolean.getBoolean("luciora.harness.exclusive") && HarnessMode.NATIVE) {
            ProbeStats.begin();
        }
    }

    @Inject(method = "render3dHud", at = @At("HEAD"), require = 1)
    private void lucioraHarness$hand(CallbackInfo ci) {
        DrawAudit.hand();
    }

    @Inject(method = "render", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/GameRenderer;renderLevel()V", shift = At.Shift.AFTER), require = 1)
    private void lucioraHarness$verify(CallbackInfo ci) {
        if ((Boolean.getBoolean("luciora.harness.scene") || Boolean.getBoolean("luciora.harness.terrainRegression")) && HarnessMode.NATIVE) {
            ProbeStats.verify();
        }
    }
}
