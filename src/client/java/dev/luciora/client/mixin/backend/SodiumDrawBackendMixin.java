package dev.luciora.client.mixin.backend;

import com.mojang.blaze3d.systems.RenderSystem;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.diagnostics.LucioraDiagnostics;
import net.caffeinemc.mods.sodium.client.gpu.device.backend.DrawBackend;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(DrawBackend.class)
abstract class SodiumDrawBackendMixin {
    @Inject(method = "chooseBackend", at = @At("HEAD"), cancellable = true)
    private static void luciora$indirect(CallbackInfoReturnable<DrawBackend> result) {
        if (RenderSystem.tryGetDevice() instanceof LucioraGpuDevice) {
            LucioraDiagnostics.info("Sodium draw backend VK_INDIRECT");
            result.setReturnValue(DrawBackend.VK_INDIRECT);
        }
    }
}
