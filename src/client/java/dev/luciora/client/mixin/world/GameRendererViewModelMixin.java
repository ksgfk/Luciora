package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.util.Optional;
import java.util.OptionalDouble;
import java.util.function.Supplier;
import net.minecraft.client.renderer.GameRenderer;
import org.joml.Vector4fc;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(GameRenderer.class)
abstract class GameRendererViewModelMixin {
    @WrapOperation(method = {"renderItemInHand", "render3dHud"}, at = @At(value = "INVOKE",
                                                                          target = "Lcom/mojang/renderpearl/api/commands/CommandEncoder;createRenderPass(Ljava/util/function/Supplier;Lcom/mojang/renderpearl/api/textures/GpuTextureView;Ljava/util/Optional;Lcom/mojang/renderpearl/api/textures/GpuTextureView;Ljava/util/OptionalDouble;)Lcom/mojang/renderpearl/api/commands/RenderPass;"))
    private RenderPass
        luciora$viewModel(CommandEncoder encoder, Supplier<String> name, GpuTextureView color, Optional<Vector4fc> clear,
                          GpuTextureView depth, OptionalDouble depthClear, Operation<RenderPass> original) {
        if (RenderSystem.getDevice() instanceof LucioraGpuDevice device && device.supportsHdrPipeline())
            return ScopedValue.where(LucioraGpuDevice.VIEW_MODEL, true).call(() -> original.call(encoder, name, color, clear, depth, depthClear));
        return original.call(encoder, name, color, clear, depth, depthClear);
    }
}
