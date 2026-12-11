package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.util.Optional;
import java.util.OptionalDouble;
import java.util.function.Supplier;
import net.minecraft.client.renderer.LevelRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(LevelRenderer.class)
abstract class OitWorldPassMixin {
    @WrapOperation(method = {"lambda$addMainPass$0", "executeAlwaysOnTop"}, at = @At(value = "INVOKE",
        target = "Lcom/mojang/renderpearl/api/commands/CommandEncoder;createRenderPass(Ljava/util/function/Supplier;Lcom/mojang/renderpearl/api/pipeline/RenderPassLayout;Lcom/mojang/renderpearl/api/textures/GpuTextureView;Ljava/util/Optional;Lcom/mojang/renderpearl/api/textures/GpuTextureView;Ljava/util/OptionalDouble;)Lcom/mojang/renderpearl/api/commands/RenderPass;"), require = 2)
    private RenderPass luciora$colorDepth(CommandEncoder encoder, Supplier<String> name, RenderPassLayout layout, GpuTextureView color,
                                          Optional<?> clearColor, GpuTextureView depth, OptionalDouble clearDepth, Operation<RenderPass> original) {
        return ScopedValue.where(LucioraGpuDevice.WORLD_STAGE, true).call(() -> original.call(encoder, name, layout, color, clearColor, depth, clearDepth));
    }

    @WrapOperation(method = {"executeWaterMask", "executeSeeThrough", "executeAlwaysOnTop"}, at = @At(value = "INVOKE",
        target = "Lcom/mojang/renderpearl/api/commands/CommandEncoder;createRenderPass(Ljava/util/function/Supplier;Lcom/mojang/renderpearl/api/pipeline/RenderPassLayout;Lcom/mojang/renderpearl/api/textures/GpuTextureView;[Lcom/mojang/renderpearl/api/textures/GpuTextureView;)Lcom/mojang/renderpearl/api/commands/RenderPass;"), require = 3)
    private RenderPass luciora$singleTarget(CommandEncoder encoder, Supplier<String> name, RenderPassLayout layout, GpuTextureView target,
                                            GpuTextureView[] additional, Operation<RenderPass> original) {
        return ScopedValue.where(LucioraGpuDevice.WORLD_STAGE, true).call(() -> original.call(encoder, name, layout, target, additional));
    }

    @WrapOperation(method = "executeOutline", at = @At(value = "INVOKE",
        target = "Lcom/mojang/renderpearl/api/commands/CommandEncoder;createRenderPass(Ljava/util/function/Supplier;Lcom/mojang/renderpearl/api/pipeline/RenderPassLayout;Lcom/mojang/renderpearl/api/textures/GpuTextureView;Ljava/util/Optional;)Lcom/mojang/renderpearl/api/commands/RenderPass;"))
    private RenderPass luciora$outline(CommandEncoder encoder, Supplier<String> name, RenderPassLayout layout, GpuTextureView target,
                                       Optional<?> clear, Operation<RenderPass> original) {
        return ScopedValue.where(LucioraGpuDevice.WORLD_STAGE, true).call(() -> original.call(encoder, name, layout, target, clear));
    }

    @WrapOperation(method = "executeOit", at = @At(value = "INVOKE", target = "Lcom/mojang/renderpearl/api/commands/CommandEncoder;createRenderPass(Lcom/mojang/renderpearl/api/commands/RenderPassDescriptor;)Lcom/mojang/renderpearl/api/commands/RenderPass;"))
    private RenderPass luciora$collect(CommandEncoder encoder, RenderPassDescriptor target, Operation<RenderPass> original) {
        if (RenderSystem.getDevice() instanceof LucioraGpuDevice device && device.activeWorldMain() != null)
            return device.openWorldStage(target);
        return original.call(encoder, target);
    }
}
