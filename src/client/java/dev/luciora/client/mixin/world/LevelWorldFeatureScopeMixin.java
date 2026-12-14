package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.llamalad7.mixinextras.sugar.Local;
import com.mojang.blaze3d.framegraph.FrameGraphBuilder;
import com.mojang.blaze3d.framegraph.FramePass;
import com.mojang.blaze3d.pipeline.RenderTarget;
import com.mojang.blaze3d.resource.RenderTargetDescriptor;
import com.mojang.blaze3d.resource.ResourceDescriptor;
import com.mojang.blaze3d.resource.ResourceHandle;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import dev.luciora.client.pipeline.WorldFrameGraph;
import dev.luciora.client.pipeline.WorldRenderQueue;
import dev.luciora.client.pipeline.WorldEnvironment;
import dev.luciora.client.pipeline.WorldViewState;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.terrain.TerrainCapture;
import dev.luciora.client.world.PartMotion;
import dev.luciora.client.world.WorldModelCaptureScope;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.LevelTargetBundle;
import net.minecraft.client.renderer.RenderPassLayouts;
import net.minecraft.client.renderer.SubmitNodeStorage;
import net.minecraft.client.renderer.feature.FeatureRenderDispatcher;
import net.minecraft.client.renderer.oit.OitStage;
import net.minecraft.client.renderer.state.OptionsRenderState;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.client.renderer.state.level.LevelRenderState;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.ModifyArg;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(LevelRenderer.class)
abstract class LevelWorldFeatureScopeMixin {
    @Shadow
    @Final
    private LevelTargetBundle targets;
    @Shadow
    @Final
    private GameRenderer gameRenderer;
    @Shadow
    private boolean currentFrameRendersEntityOutline;
    @Shadow
    @Final
    private LevelRenderState levelRenderState;
    @Shadow
    @Final
    private OptionsRenderState optionsRenderState;
    @Shadow
    protected abstract boolean frameHasAlwaysOnTopGizmos();

    @Shadow
    protected abstract boolean shouldRenderSky();

    @Inject(method = "render", at = @At("HEAD"))
    private void luciora$frame(CallbackInfo ci) {
        if (RenderSystem.getDevice() instanceof LucioraGpuDevice device && device.supportsHdrPipeline())
            PartMotion.frame(Minecraft.getInstance().level, device.nativeRenderer().urpMotion(),
                             ((WorldEnvironment.Owner)levelRenderState).luciora$environment().handLights(), levelRenderState.cameraRenderState.pos);
        else
            PartMotion.frame(null, false, null, null);
    }

    @WrapOperation(method = "render", at = @At(value = "NEW", target = "com/mojang/blaze3d/framegraph/FrameGraphBuilder"))
    private FrameGraphBuilder luciora$worldGraph(Operation<FrameGraphBuilder> original, @Local(argsOnly = true) CameraRenderState camera,
                                                 @Local(argsOnly = true, ordinal = 1) boolean consistentDepth, @Local FeatureRenderDispatcher.PreparedFrame features) {
        var graph = original.call();
        var projection = TerrainCapture.worldProjection();
        if (projection != null && RenderSystem.getDevice() instanceof LucioraGpuDevice)
            ((WorldFrameGraph.Owner)graph).luciora$worldGraph().setView(new WorldViewState(projection, camera, levelRenderState, optionsRenderState,
                camera.fogData.color, shouldRenderSky(), gameRenderer.useImprovedTransparency(), features.hasAnyWaterMask(),
                currentFrameRendersEntityOutline, consistentDepth && frameHasAlwaysOnTopGizmos()));
        return graph;
    }

    @WrapOperation(method = "render", at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/framegraph/FrameGraphBuilder;createInternal(Ljava/lang/String;Lcom/mojang/blaze3d/resource/ResourceDescriptor;)Lcom/mojang/blaze3d/resource/ResourceHandle;"), require = 7)
    private ResourceHandle<RenderTarget> luciora$worldTarget(FrameGraphBuilder graph, String name, ResourceDescriptor<RenderTarget> descriptor,
                                                             Operation<ResourceHandle<RenderTarget>> original) {
        var handle = original.call(graph, name, descriptor);
        if (RenderSystem.getDevice() instanceof LucioraGpuDevice && descriptor instanceof RenderTargetDescriptor target) {
            switch (name) {
                case "depth_bounds", "depth_bounds_culled", "transmittance", "accumulate", "water_mask", "always_on_top_depth" ->
                    ((WorldFrameGraph.Owner)graph).luciora$worldGraph().offerLayout(handle, target, name);
            }
        }
        return handle;
    }

    @WrapOperation(method = "addMainPass", at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/framegraph/FrameGraphBuilder;addPass(Ljava/lang/String;)Lcom/mojang/blaze3d/framegraph/FramePass;"), require = 1)
    private FramePass luciora$worldNode(FrameGraphBuilder graph, String name, Operation<FramePass> original) {
        if (!(RenderSystem.getDevice() instanceof LucioraGpuDevice))
            return original.call(graph, name);
        return ((WorldFrameGraph.Owner)graph).luciora$worldGraph().stage(name, () -> original.call(graph, "luciora_world"));
    }

    @WrapOperation(method = "addMainPass", at = @At(value = "INVOKE", ordinal = 0, target = "Lcom/mojang/blaze3d/framegraph/FramePass;readsAndWrites(Lcom/mojang/blaze3d/resource/ResourceHandle;)Lcom/mojang/blaze3d/resource/ResourceHandle;"), require = 1)
    private <T> ResourceHandle<T> luciora$worldMainVersion(FramePass pass, ResourceHandle<T> input, Operation<ResourceHandle<T>> original,
                                                           @Local FrameGraphBuilder graph) {
        if (!(RenderSystem.getDevice() instanceof LucioraGpuDevice))
            return original.call(pass, input);
        return ((WorldFrameGraph.Owner)graph).luciora$worldGraph().writeMain(pass, input, () -> original.call(pass, input));
    }

    @WrapOperation(method = "addMainPass", at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/framegraph/FramePass;executes(Ljava/lang/Runnable;)V"), require = 1)
    private void luciora$worldTask(FramePass pass, Runnable task, Operation<Void> original, @Local FrameGraphBuilder graph) {
        if (RenderSystem.getDevice() instanceof LucioraGpuDevice device) {
            var world = ((WorldFrameGraph.Owner)graph).luciora$worldGraph();
            var stages = world.append(pass, world.isClearStage() ? () -> {} : task);
            int flags = world.stages() | WorldFrameGraph.CLEAR | WorldFrameGraph.SKY;
            var outline = world.finishesWorld() && currentFrameRendersEntityOutline ? targets.entityOutline : null;
            var mainVersion = targets.main;
            original.call(pass, (Runnable)() -> {
                var main = mainVersion.get();
                var builder = RenderPassDescriptor.builder(() -> "luciora_world", RenderPassLayouts.COLOR_DEPTH);
                builder.withAttachment(main.getColorTextureView());
                builder.withAttachment(main.getDepthTextureView());
                var target = builder.build();
                device.recordWorldNode(target, outline == null ? null : outline.get().getColorTextureView(), world.view(), flags, stages);
            });
        } else
            original.call(pass, task);
    }

    @ModifyArg(method = "executeClassicTransparency", index = 1, at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/CloudRenderer;render(Lnet/minecraft/client/CloudStatus;Lcom/mojang/renderpearl/api/commands/RenderPass;)V"))
    private RenderPass luciora$cloudQueue(RenderPass pass) {
        WorldRenderQueue.CLOUDS.mark(pass);
        return pass;
    }

    @ModifyArg(method = "executeClassicTransparency", index = 1, at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/WeatherEffectRenderer;render(Lnet/minecraft/client/renderer/state/level/WeatherRenderState;Lcom/mojang/renderpearl/api/commands/RenderPass;Lnet/minecraft/client/renderer/oit/OitStage;)V"))
    private RenderPass luciora$weatherQueue(RenderPass pass) {
        WorldRenderQueue.WEATHER.mark(pass);
        return pass;
    }

    @ModifyArg(method = "executeClassicTransparency", index = 1, at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/WorldBorderRenderer;render(Lnet/minecraft/client/renderer/state/level/WorldBorderRenderState;Lcom/mojang/renderpearl/api/commands/RenderPass;Lnet/minecraft/world/phys/Vec3;DLnet/minecraft/client/renderer/oit/OitStage;)V"))
    private RenderPass luciora$borderQueue(RenderPass pass) {
        WorldRenderQueue.WORLD_BORDER.mark(pass);
        return pass;
    }

    @ModifyArg(method = "executeOit", index = 1, at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/WeatherEffectRenderer;render(Lnet/minecraft/client/renderer/state/level/WeatherRenderState;Lcom/mojang/renderpearl/api/commands/RenderPass;Lnet/minecraft/client/renderer/oit/OitStage;)V"))
    private RenderPass luciora$oitWeather(RenderPass pass, @Local OitStage stage) {
        WorldRenderQueue.WEATHER.mark(pass, stage);
        return pass;
    }

    @ModifyArg(method = "executeOit", index = 1, at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/WorldBorderRenderer;render(Lnet/minecraft/client/renderer/state/level/WorldBorderRenderState;Lcom/mojang/renderpearl/api/commands/RenderPass;Lnet/minecraft/world/phys/Vec3;DLnet/minecraft/client/renderer/oit/OitStage;)V"))
    private RenderPass luciora$oitBorder(RenderPass pass, @Local OitStage stage) {
        WorldRenderQueue.WORLD_BORDER.mark(pass, stage);
        return pass;
    }

    @WrapOperation(
        method = "render",
        at = @At(
            value = "INVOKE",
            target = "Lnet/minecraft/client/renderer/feature/FeatureRenderDispatcher;prepareFrame(Lnet/minecraft/client/renderer/SubmitNodeStorage;)Lnet/minecraft/client/renderer/feature/FeatureRenderDispatcher$PreparedFrame;"))
    private FeatureRenderDispatcher.PreparedFrame
    luciora$scopeWorldModels(
        FeatureRenderDispatcher dispatcher, SubmitNodeStorage storage,
        Operation<FeatureRenderDispatcher.PreparedFrame> original) {
        WorldModelCaptureScope.enter();
        try {
            return original.call(dispatcher, storage);
        } finally {
            PartMotion.finish();
            WorldModelCaptureScope.exit();
        }
    }
}
