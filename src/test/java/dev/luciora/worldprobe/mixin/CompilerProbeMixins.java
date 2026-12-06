package dev.luciora.worldprobe.mixin;

import dev.luciora.bridge.NativeEnvironment;
import dev.luciora.bridge.NativeShaderPack;
import dev.luciora.worldprobe.WorldIntegrationProbe;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(targets = "dev.luciora.client.renderpearl.GlslInputs", remap = false)
abstract class GlslInputsProbeMixin {
    @Inject(method = "preprocess", at = @At("HEAD"))
    private static void lucioraProbe$preprocess(CallbackInfoReturnable<Object> ci) {
        WorldIntegrationProbe.shadercCall();
    }
}

@Mixin(targets = "dev.luciora.client.renderpearl.GlslTranslator", remap = false)
abstract class GlslTranslatorProbeMixin {
    @Inject(method = "compile", at = @At("HEAD"))
    private static void lucioraProbe$compileSpirv(CallbackInfoReturnable<byte[]> ci) {
        WorldIntegrationProbe.shadercCall();
    }

    @Inject(method = "hlsl", at = @At("HEAD"))
    private static void lucioraProbe$crossCompile(CallbackInfoReturnable<String> ci) {
        WorldIntegrationProbe.spirvCrossCall();
    }
}

@Mixin(value = NativeEnvironment.class, remap = false)
abstract class NativeCompilerProbeMixin {
    @Inject(method = "compileShaderPack", at = @At("HEAD"))
    private void lucioraProbe$compile(CallbackInfoReturnable<NativeShaderPack> ci) {
        WorldIntegrationProbe.dxcCall();
    }
}
