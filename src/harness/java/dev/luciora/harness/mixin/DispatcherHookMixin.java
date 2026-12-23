package dev.luciora.harness.mixin;

import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(SectionRenderDispatcher.class)
abstract class DispatcherHookMixin {
    @Inject(method = "uploadTerrainBuffersToGpu", at = @At("HEAD"))
    private void lucioraHarness$conflict(CallbackInfo ci) {
    }
}
