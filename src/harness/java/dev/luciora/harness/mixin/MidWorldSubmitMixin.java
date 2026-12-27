package dev.luciora.harness.mixin;

import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.frontend.FrontendCommandEncoder;
import dev.luciora.harness.ConflictProbe;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(FrontendCommandEncoder.class)
abstract class MidWorldSubmitMixin {
    @Inject(method = "createRenderPass", at = @At("HEAD"))
    private void lucioraHarness$midWorldSubmit(RenderPassDescriptor descriptor, CallbackInfoReturnable<?> ci) {
        ConflictProbe.beforeCreateRenderPass(descriptor);
    }
}
