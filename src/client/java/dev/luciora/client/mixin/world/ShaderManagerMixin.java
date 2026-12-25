package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.llamalad7.mixinextras.sugar.Local;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.pipeline.PolygonMode;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.world.Pipelines;
import dev.luciora.client.world.ShaderOrigins;
import dev.luciora.diagnostics.LucioraDiagnostics;

import java.io.IOException;

import net.minecraft.client.renderer.ShaderManager;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.resources.Resource;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(ShaderManager.class)
abstract class ShaderManagerMixin {
    @Unique
    private static final ThreadLocal<ShaderOrigins> luciora$loading = new ThreadLocal<>();

    @Inject(method = "loadConfigs", at = @At("HEAD"))
    private static void luciora$start(CallbackInfoReturnable<ShaderManager.Configs> result) {
        luciora$loading.set(new ShaderOrigins());
    }

    @WrapOperation(method = {"loadShader", "loadInclude"}, at = @At(value = "INVOKE", target = "Lnet/minecraft/server/packs/resources/Resource;readAllAsString()Ljava/lang/String;"))
    private static String luciora$origin(Resource file, Operation<String> original, @Local(argsOnly = true) Identifier path) throws IOException {
        String source = original.call(file);
        luciora$loading.get().record(path.toString(), file.sourcePackId(), source);
        return source;
    }

    @Inject(method = "loadConfigs", at = @At("RETURN"))
    private static void luciora$finish(CallbackInfoReturnable<ShaderManager.Configs> result) {
        Pipelines.sources(result.getReturnValue(), luciora$loading.get());
        luciora$loading.remove();
    }

    @Inject(method = "apply", at = @At("RETURN"))
    private void luciora$reloadPipelines(CallbackInfo ci) {
        if (RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device) {
            device.tryReloadPipelineConfigs();
            var source = Pipelines.activeSource();
            if (source != null) {
                int audited = 0;
                int warmed = 0;
                boolean wireframeOk = device.getDeviceInfo().features().wireframeFillMode();
                for (var pipeline : Pipelines.registeredSnapshot()) {
                    if (pipeline == null || pipeline.getShaders().get(ShaderType.VERTEX) == null || pipeline.getShaders().get(ShaderType.FRAGMENT) == null) {
                        continue;
                    }
                    boolean trusted = Pipelines.trusted(pipeline, source);
                    audited++;
                    if (pipeline.getPolygonMode() == PolygonMode.WIREFRAME && !wireframeOk) {
                        continue;
                    }
                    if (device.prewarmShader(pipeline, source, trusted)) {
                        warmed++;
                    }
                }
                LucioraDiagnostics.info("Pre-audited " + audited + " RenderPipelines (warmed " + warmed + ")");
            }
        }
    }
}
