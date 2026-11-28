package dev.raynium.client.mixin.world;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.blaze3d.pipeline.RenderTarget;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import dev.raynium.client.pipeline.WorldRenderQueue;
import dev.raynium.client.pipeline.RenderPassEvent;
import java.util.Optional;
import java.util.OptionalDouble;
import java.util.function.Supplier;
import net.minecraft.client.renderer.SkyRenderer;
import org.joml.Vector4fc;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(SkyRenderer.class)
abstract class SkyWorldPassMixin {
    @WrapOperation(method = "render", at = @At(value = "INVOKE",
        target = "Lcom/mojang/blaze3d/pipeline/RenderTarget;getColorTextureView()Lcom/mojang/renderpearl/api/textures/GpuTextureView;"))
    private GpuTextureView raynium$skyColor(RenderTarget target, Operation<GpuTextureView> original) {
        if (RenderSystem.getDevice() instanceof RayniumGpuDevice device && device.activeWorldMain() != null)
            return device.activeWorldMain().colorAttachments().getFirst().textureView();
        return original.call(target);
    }

    @WrapOperation(method = "render", at = @At(value = "INVOKE",
        target = "Lcom/mojang/blaze3d/pipeline/RenderTarget;getDepthTextureView()Lcom/mojang/renderpearl/api/textures/GpuTextureView;"))
    private GpuTextureView raynium$skyDepth(RenderTarget target, Operation<GpuTextureView> original) {
        if (RenderSystem.getDevice() instanceof RayniumGpuDevice device && device.activeWorldMain() != null)
            return device.activeWorldMain().depthAttachment().textureView();
        return original.call(target);
    }

    @WrapOperation(method = "render", at = @At(value = "INVOKE",
        target = "Lcom/mojang/renderpearl/api/commands/CommandEncoder;createRenderPass(Ljava/util/function/Supplier;Lcom/mojang/renderpearl/api/textures/GpuTextureView;Ljava/util/Optional;Lcom/mojang/renderpearl/api/textures/GpuTextureView;Ljava/util/OptionalDouble;)Lcom/mojang/renderpearl/api/commands/RenderPass;"))
    private RenderPass raynium$sky(CommandEncoder encoder, Supplier<String> name, GpuTextureView color, Optional<Vector4fc> clear,
                                  GpuTextureView depth, OptionalDouble depthClear, Operation<RenderPass> original) {
        if (RenderSystem.getDevice() instanceof RayniumGpuDevice device && device.activeWorldMain() != null) {
            device.advanceWorldEvent(RenderPassEvent.BEFORE_SKY);
            var pass = device.openWorldStage(device::activeWorldMain);
            WorldRenderQueue.SKY.mark(pass);
            return pass;
        }
        return original.call(encoder, name, color, clear, depth, depthClear);
    }
}
