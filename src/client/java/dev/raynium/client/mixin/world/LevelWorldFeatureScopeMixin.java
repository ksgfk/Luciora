package dev.raynium.client.mixin.world;

import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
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
import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.raynium.client.pipeline.WorldAttachment;
import dev.raynium.client.pipeline.WorldFrameGraph;
import dev.raynium.client.pipeline.WorldFrameTarget;
import dev.raynium.client.pipeline.WorldRenderPassScope;
import dev.raynium.client.pipeline.WorldRenderQueue;
import dev.raynium.client.pipeline.WorldViewState;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import dev.raynium.client.terrain.TerrainCapture;
import dev.raynium.client.world.WorldModelCaptureScope;
import java.util.Map;
import java.util.Optional;
import java.util.OptionalDouble;
import java.util.function.Supplier;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.LevelTargetBundle;
import net.minecraft.client.renderer.SubmitNodeStorage;
import net.minecraft.client.renderer.chunk.ChunkSectionsToRender;
import net.minecraft.client.renderer.feature.FeatureRenderDispatcher;
import net.minecraft.client.renderer.oit.OitStage;
import net.minecraft.client.renderer.state.OptionsRenderState;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.client.renderer.state.level.LevelRenderState;
import net.minecraft.world.level.dimension.DimensionType.Skybox;
import net.minecraft.world.level.material.FogType;
import org.joml.Vector4f;
import org.joml.Vector4fc;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.ModifyArg;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(LevelRenderer.class)
abstract class LevelWorldFeatureScopeMixin {
    @Unique
    private static final ScopedValue<RenderTarget> RAYNIUM_MAIN = ScopedValue.newInstance();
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

    @WrapOperation(method = "render", at = @At(value = "NEW", target = "com/mojang/blaze3d/framegraph/FrameGraphBuilder"))
    private FrameGraphBuilder raynium$worldGraph(Operation<FrameGraphBuilder> original, @Local(argsOnly = true) CameraRenderState camera,
                                                 @Local(argsOnly = true) Vector4f clear, @Local(argsOnly = true, ordinal = 1) boolean sky,
                                                 @Local(argsOnly = true, ordinal = 2) boolean consistentDepth, @Local FeatureRenderDispatcher.PreparedFrame features) {
        var graph = original.call();
        if (!(RenderSystem.getDevice() instanceof RayniumGpuDevice))
            return graph;
        var projection = TerrainCapture.worldProjection();
        boolean renderSky = sky && camera.fogType != FogType.POWDER_SNOW && camera.fogType != FogType.LAVA &&
                            !camera.entityRenderState.doesMobEffectBlockSky && levelRenderState.skyRenderState.skybox != Skybox.NONE;
        if (projection != null)
            ((WorldFrameGraph.Owner)graph).raynium$worldGraph().setView(new WorldViewState(projection, camera, levelRenderState, optionsRenderState, clear, renderSky, gameRenderer.useImprovedTransparency(), features.hasAnyWaterMask(), currentFrameRendersEntityOutline, consistentDepth && frameHasAlwaysOnTopGizmos()));
        return graph;
    }

    @WrapOperation(method = "render", at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/framegraph/FrameGraphBuilder;createInternal(Ljava/lang/String;Lcom/mojang/blaze3d/resource/ResourceDescriptor;)Lcom/mojang/blaze3d/resource/ResourceHandle;"), require = 7)
    private ResourceHandle<RenderTarget> raynium$worldTarget(FrameGraphBuilder graph, String name, ResourceDescriptor<RenderTarget> descriptor,
                                                             Operation<ResourceHandle<RenderTarget>> original) {
        var handle = original.call(graph, name, descriptor);
        if (RenderSystem.getDevice() instanceof RayniumGpuDevice device && descriptor instanceof RenderTargetDescriptor target) {
            switch (name) {
                case "depth_bounds", "depth_bounds_culled", "transmittance", "accumulate", "cloud_depth", "terrain_depth", "always_on_top_depth" ->
                    ((WorldFrameGraph.Owner)graph).raynium$worldGraph().offerLocal(handle, target, () -> new WorldFrameTarget(name, target, device));
            }
        }
        return handle;
    }

    @WrapOperation(method = {"render", "addSkyPass", "addMainPass"}, at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/framegraph/FrameGraphBuilder;addPass(Ljava/lang/String;)Lcom/mojang/blaze3d/framegraph/FramePass;"), require = 3)
    private FramePass raynium$worldNode(FrameGraphBuilder graph, String name, Operation<FramePass> original) {
        if (!(RenderSystem.getDevice() instanceof RayniumGpuDevice))
            return original.call(graph, name);
        return ((WorldFrameGraph.Owner)graph).raynium$worldGraph().stage(name, () -> original.call(graph, "raynium_world"));
    }

    @WrapOperation(method = {"render", "addSkyPass", "addMainPass"}, at = @At(value = "INVOKE", ordinal = 0, target = "Lcom/mojang/blaze3d/framegraph/FramePass;readsAndWrites(Lcom/mojang/blaze3d/resource/ResourceHandle;)Lcom/mojang/blaze3d/resource/ResourceHandle;"), require = 3)
    private <T> ResourceHandle<T> raynium$worldMainVersion(FramePass pass, ResourceHandle<T> input, Operation<ResourceHandle<T>> original,
                                                           @Local FrameGraphBuilder graph) {
        if (!(RenderSystem.getDevice() instanceof RayniumGpuDevice))
            return original.call(pass, input);
        return ((WorldFrameGraph.Owner)graph).raynium$worldGraph().writeMain(pass, input, () -> original.call(pass, input));
    }

    @WrapOperation(method = {"render", "addSkyPass", "addMainPass"}, at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/framegraph/FramePass;executes(Ljava/lang/Runnable;)V"), require = 3)
    private void raynium$worldTask(FramePass pass, Runnable task, Operation<Void> original, @Local FrameGraphBuilder graph) {
        if (RenderSystem.getDevice() instanceof RayniumGpuDevice device) {
            var world = ((WorldFrameGraph.Owner)graph).raynium$worldGraph();
            var stages = world.append(pass, world.isClearStage() ? () -> {} : task);
            int flags = world.stages();
            var attachments = world.finishesWorld()
                                  ? WorldAttachment.capture(targets, gameRenderer.useImprovedTransparency(), currentFrameRendersEntityOutline)
                                  : null;
            var mainVersion = targets.main;
            original.call(pass, (Runnable)() -> {
                var main = mainVersion.get();
                var target = RenderPassDescriptor.builder(() -> "raynium_world").withColorAttachment(main.getColorTextureView()).withDepthAttachment(main.getDepthTextureView()).build();
                ScopedValue.where(RAYNIUM_MAIN, main).run(() -> device.recordWorldNode(target, attachments == null ? Map.of() : WorldAttachment.resolve(pass, attachments), world.view(), flags, stages));
            });
        } else
            original.call(pass, task);
    }

    @WrapOperation(method = {"lambda$addMainPass$0", "executeOit"}, at = @At(value = "INVOKE", ordinal = 0, target = "Lcom/mojang/blaze3d/resource/ResourceHandle;get()Ljava/lang/Object;"), require = 2)
    private Object raynium$nodeMain(ResourceHandle<?> handle, Operation<Object> original) {
        return RAYNIUM_MAIN.isBound() ? RAYNIUM_MAIN.get() : original.call(handle);
    }

    @WrapOperation(method = {"executeOit", "executeDepthBoundsCull"}, at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/GameRenderer;mainRenderTarget()Lcom/mojang/blaze3d/pipeline/RenderTarget;"), require = 3)
    private RenderTarget raynium$nodeMain(GameRenderer renderer, Operation<RenderTarget> original) {
        return RAYNIUM_MAIN.isBound() ? RAYNIUM_MAIN.get() : original.call(renderer);
    }

    @WrapOperation(method = {"lambda$addMainPass$0", "executeAlwaysOnTop", "executeOutline"}, at = @At(value = "INVOKE", target = "Lcom/mojang/renderpearl/api/commands/CommandEncoder;createRenderPass(Ljava/util/function/Supplier;Lcom/mojang/renderpearl/api/textures/GpuTextureView;Ljava/util/Optional;Lcom/mojang/renderpearl/api/textures/GpuTextureView;Ljava/util/OptionalDouble;)Lcom/mojang/renderpearl/api/commands/RenderPass;"), require = 3)
    private RenderPass raynium$worldGeometry(CommandEncoder encoder, Supplier<String> name, GpuTextureView color, Optional<Vector4fc> clear,
                                             GpuTextureView depth, OptionalDouble depthClear, Operation<RenderPass> original) {
        if (RenderSystem.getDevice() instanceof RayniumGpuDevice device && device.activeWorldMain() != null) {
            var builder = RenderPassDescriptor.builder(name).withColorAttachment(color, clear);
            if (depth != null)
                builder.withDepthAttachment(depth, depthClear);
            return device.openWorldStage(builder.build());
        }
        return original.call(encoder, name, color, clear, depth, depthClear);
    }

    @WrapOperation(method = "executeSeeThrough", at = @At(value = "INVOKE",
                                                          target = "Lcom/mojang/renderpearl/api/commands/CommandEncoder;createRenderPass(Lcom/mojang/renderpearl/api/commands/RenderPassDescriptor;)Lcom/mojang/renderpearl/api/commands/RenderPass;"))
    private RenderPass
    raynium$seeThrough(CommandEncoder encoder, RenderPassDescriptor descriptor, Operation<RenderPass> original) {
        if (RenderSystem.getDevice() instanceof RayniumGpuDevice device && device.activeWorldMain() != null)
            return device.openWorldStage(descriptor);
        return original.call(encoder, descriptor);
    }

    @WrapOperation(method = "executeOitWaterMask", at = @At(value = "INVOKE",
                                                            target = "Lcom/mojang/renderpearl/api/commands/CommandEncoder;createRenderPass(Lcom/mojang/renderpearl/api/commands/RenderPassDescriptor;)Lcom/mojang/renderpearl/api/commands/RenderPass;"))
    private RenderPass
    raynium$waterMask(CommandEncoder encoder, RenderPassDescriptor descriptor, Operation<RenderPass> original) {
        if (!(RenderSystem.getDevice() instanceof RayniumGpuDevice device) || device.activeWorldMain() == null)
            return original.call(encoder, descriptor);
        var pass = device.openWorldStage(descriptor);
        WorldRenderQueue.WATER_MASK.mark(pass);
        return pass;
    }

    @ModifyArg(method = "executeClassicTransparency", index = 1, at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/CloudRenderer;render(Lnet/minecraft/client/CloudStatus;Lcom/mojang/renderpearl/api/commands/RenderPass;)V"))
    private RenderPass raynium$cloudQueue(RenderPass pass) {
        WorldRenderQueue.CLOUDS.mark(pass);
        return pass;
    }

    @ModifyArg(method = "executeClassicTransparency", index = 1, at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/WeatherEffectRenderer;render(Lnet/minecraft/client/renderer/state/level/WeatherRenderState;Lcom/mojang/renderpearl/api/commands/RenderPass;)V"))
    private RenderPass raynium$weatherQueue(RenderPass pass) {
        WorldRenderQueue.WEATHER.mark(pass);
        return pass;
    }

    @ModifyArg(method = "executeClassicTransparency", index = 1, at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/WorldBorderRenderer;render(Lnet/minecraft/client/renderer/state/level/WorldBorderRenderState;Lcom/mojang/renderpearl/api/commands/RenderPass;Lnet/minecraft/world/phys/Vec3;D)V"))
    private RenderPass raynium$borderQueue(RenderPass pass) {
        WorldRenderQueue.WORLD_BORDER.mark(pass);
        return pass;
    }

    @ModifyArg(method = "executeOit", index = 2, at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/WeatherEffectRenderer;renderOit(Lnet/minecraft/client/renderer/oit/OitStage;Lnet/minecraft/client/renderer/state/level/WeatherRenderState;Lcom/mojang/renderpearl/api/commands/RenderPass;)V"))
    private RenderPass raynium$oitWeather(RenderPass pass, @Local OitStage stage) {
        WorldRenderQueue.WEATHER.mark(pass, stage);
        return pass;
    }

    @ModifyArg(method = "executeOit", index = 4, at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/WorldBorderRenderer;renderOit(Lnet/minecraft/client/renderer/state/level/WorldBorderRenderState;Lnet/minecraft/world/phys/Vec3;DLnet/minecraft/client/renderer/oit/OitStage;Lcom/mojang/renderpearl/api/commands/RenderPass;)V"))
    private RenderPass raynium$oitBorder(RenderPass pass, @Local OitStage stage) {
        WorldRenderQueue.WORLD_BORDER.mark(pass, stage);
        return pass;
    }

    @WrapMethod(method = "executeOit")
    private void raynium$worldOit(ChunkSectionsToRender terrain, FeatureRenderDispatcher.PreparedFrame features, Operation<Void> original) {
        WorldRenderPassScope.runOit(() -> original.call(terrain, features));
    }

    @WrapOperation(method = "executeOit", at = @At(value = "INVOKE", ordinal = 1,
                                                   target = "Lnet/minecraft/client/renderer/LevelRenderer;executeOitWaterMask(Lnet/minecraft/client/renderer/feature/FeatureRenderDispatcher$PreparedFrame;Lcom/mojang/blaze3d/pipeline/RenderTarget;)V"))
    private void
    raynium$reuseWaterMask(LevelRenderer level, FeatureRenderDispatcher.PreparedFrame features,
                           RenderTarget main, Operation<Void> original) {
        if (!(RenderSystem.getDevice() instanceof RayniumGpuDevice device) || device.activeWorldMain() == null)
            original.call(level, features, main);
    }

    @WrapOperation(
        method = "render",
        at = @At(
            value = "INVOKE",
            target = "Lnet/minecraft/client/renderer/feature/FeatureRenderDispatcher;prepareFrame(Lnet/minecraft/client/renderer/SubmitNodeStorage;)Lnet/minecraft/client/renderer/feature/FeatureRenderDispatcher$PreparedFrame;"))
    private FeatureRenderDispatcher.PreparedFrame
    raynium$scopeWorldModels(
        FeatureRenderDispatcher dispatcher, SubmitNodeStorage storage,
        Operation<FeatureRenderDispatcher.PreparedFrame> original) {
        WorldModelCaptureScope.enter();
        try {
            return original.call(dispatcher, storage);
        } finally {
            WorldModelCaptureScope.exit();
        }
    }
}
