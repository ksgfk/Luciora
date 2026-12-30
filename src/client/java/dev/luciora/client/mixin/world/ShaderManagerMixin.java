package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.llamalad7.mixinextras.sugar.Local;
import com.llamalad7.mixinextras.sugar.Share;
import com.llamalad7.mixinextras.sugar.ref.LocalRef;
import com.mojang.blaze3d.pipeline.PipelineBuilder;
import com.mojang.blaze3d.pipeline.PipelineCache;
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.pipeline.PolygonMode;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.world.Pipelines;
import dev.luciora.client.world.ShaderOrigins;
import dev.luciora.diagnostics.LucioraDiagnostics;

import java.io.IOException;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.Executor;
import java.util.function.Supplier;

import net.minecraft.client.renderer.ShaderManager;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.resources.PreparableReloadListener;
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
        var configs = result.getReturnValue();
        var origins = luciora$loading.get();
        luciora$loading.remove();
        if (configs != null && origins != null) {
            Pipelines.registerSource(configs, origins);
            if (RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device) {
                device.registerReloadShaderSource(configs);
            }
        }
    }

    @WrapOperation(
        method = "reload",
        at = @At(value = "INVOKE", target = "Ljava/util/concurrent/CompletableFuture;supplyAsync(Ljava/util/function/Supplier;Ljava/util/concurrent/Executor;)Ljava/util/concurrent/CompletableFuture;"))
    private CompletableFuture<ShaderManager.Configs> luciora$trackReloadSource(
        Supplier<ShaderManager.Configs> supplier,
        Executor executor,
        Operation<CompletableFuture<ShaderManager.Configs>> original,
        @Local(argsOnly = true) PreparableReloadListener.SharedState sharedState,
        @Share("reloadAttempt") LocalRef<Pipelines.ReloadAttempt> reloadAttemptRef
    ) {
        var attempt = Pipelines.startShaderReload(sharedState, ShaderManagerMixin::luciora$abandonReloadSource);
        reloadAttemptRef.set(attempt);
        Supplier<ShaderManager.Configs> tracked = () -> {
            ShaderManager.Configs configs = supplier.get();
            if (configs != null) {
                attempt.bindSource(configs);
            }
            return configs;
        };
        return original.call(tracked, executor);
    }

    @Inject(method = "reload", at = @At("RETURN"))
    private void luciora$watchReloadCompletion(
        CallbackInfoReturnable<CompletableFuture<Void>> cir,
        @Share("reloadAttempt") LocalRef<Pipelines.ReloadAttempt> reloadAttemptRef
    ) {
        var attempt = reloadAttemptRef.get();
        if (attempt != null) {
            attempt.watchListenerFuture(cir.getReturnValue());
        }
    }

    @Unique
    private static void luciora$abandonReloadSource(ShaderSource abandoned) {
        Pipelines.abandonSource(abandoned);
        if (RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device) {
            device.retireShaderSource(abandoned);
        }
    }

    @WrapOperation(
        method = "apply",
        at = @At(value = "NEW", target = "(Lcom/mojang/blaze3d/pipeline/PipelineBuilder;Lcom/mojang/blaze3d/pipeline/ShaderSource;)Lcom/mojang/blaze3d/pipeline/PipelineCache;"))
    private PipelineCache luciora$captureAppliedSource(
        PipelineBuilder builder,
        ShaderSource source,
        Operation<PipelineCache> original,
        @Share("appliedSource") LocalRef<ShaderSource> appliedSource
    ) {
        appliedSource.set(source);
        return original.call(builder, source);
    }

    @WrapOperation(
        method = "apply",
        at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/systems/RenderSystem;setCurrentPipelineCache(Lcom/mojang/blaze3d/pipeline/PipelineCache;)Lcom/mojang/blaze3d/pipeline/PipelineCache;"))
    private PipelineCache luciora$activateAppliedSource(
        PipelineCache cache,
        Operation<PipelineCache> original,
        @Share("appliedSource") LocalRef<ShaderSource> appliedSource
    ) {
        PipelineCache previous = original.call(cache);
        ShaderSource source = appliedSource.get();
        if (source != null) {
            Pipelines.activateSource(source);
        }
        return previous;
    }

    @Inject(method = "apply", at = @At("RETURN"))
    private void luciora$reloadPipelines(CallbackInfo ci, @Share("appliedSource") LocalRef<ShaderSource> appliedSource) {
        if (RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device) {
            ShaderSource source = appliedSource.get();
            if (source == null) {
                source = Pipelines.activeSource();
            }
            device.onShaderReloadApplied(source);
            device.drainCanvasPrewarms();
            device.tryReloadPipelineConfigs();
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
