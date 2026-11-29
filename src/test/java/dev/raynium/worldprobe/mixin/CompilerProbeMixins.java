package dev.raynium.worldprobe.mixin;

import dev.raynium.bridge.NativeEnvironment;
import dev.raynium.bridge.NativeShaderPack;
import dev.raynium.worldprobe.WorldIntegrationProbe;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(targets = "dev.raynium.client.renderpearl.GlslInputs", remap = false)
abstract class GlslInputsProbeMixin {
    @Inject(method = "preprocess", at = @At("HEAD"))
    private static void rayniumProbe$preprocess(CallbackInfoReturnable<Object> ci) {
        WorldIntegrationProbe.shadercCall();
    }
}

@Mixin(targets = "dev.raynium.client.renderpearl.GlslTranslator", remap = false)
abstract class GlslTranslatorProbeMixin {
    @Inject(method = "stage", at = @At("HEAD"))
    private void rayniumProbe$translate(CallbackInfoReturnable<String> ci) {
        WorldIntegrationProbe.shadercCall();
        WorldIntegrationProbe.spirvCrossCall();
    }
}

@Mixin(value = NativeEnvironment.class, remap = false)
abstract class NativeCompilerProbeMixin {
    @Inject(method = "compileShaderPack", at = @At("HEAD"))
    private void rayniumProbe$compile(CallbackInfoReturnable<NativeShaderPack> ci) {
        WorldIntegrationProbe.dxcCall();
    }
}
