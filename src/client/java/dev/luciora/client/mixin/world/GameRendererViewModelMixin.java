package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import java.util.function.Supplier;
import net.minecraft.client.renderer.GameRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(GameRenderer.class)
abstract class GameRendererViewModelMixin {
    @WrapOperation(method = {"renderItemInHand", "render3dHud"}, at = @At(value = "INVOKE",
                                                                          target = "Lcom/mojang/renderpearl/api/commands/CommandEncoder;createRenderPass(Ljava/util/function/Supplier;Lcom/mojang/renderpearl/api/pipeline/RenderPassLayout;Lcom/mojang/renderpearl/api/textures/GpuTextureView;[Lcom/mojang/renderpearl/api/textures/GpuTextureView;)Lcom/mojang/renderpearl/api/commands/RenderPass;"))
    private RenderPass
        luciora$viewModel(CommandEncoder encoder, Supplier<String> name, RenderPassLayout layout, GpuTextureView color,
                          GpuTextureView[] additional, Operation<RenderPass> original) {
        if (RenderSystem.getDevice() instanceof LucioraGpuDevice device && device.supportsHdrPipeline() && additional.length == 1)
            return ScopedValue.where(LucioraGpuDevice.VIEW_MODEL, true).call(() -> original.call(encoder, name, layout, color, additional));
        return original.call(encoder, name, layout, color, additional);
    }
}
