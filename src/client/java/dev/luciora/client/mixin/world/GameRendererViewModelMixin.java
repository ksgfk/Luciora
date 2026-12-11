package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.blaze3d.pipeline.RenderTarget;
import com.mojang.blaze3d.resource.GraphicsResourceAllocator;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.util.function.Supplier;
import net.minecraft.client.gui.render.GuiRenderer;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.PostChain;
import net.minecraft.client.renderer.Projection;
import org.joml.Matrix4f;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(GameRenderer.class)
abstract class GameRendererViewModelMixin {
    @Shadow @Final private Projection hudProjection;

    @ModifyExpressionValue(method = "useImprovedTransparency", at = @At(value = "FIELD",
        target = "Lnet/minecraft/client/renderer/state/OptionsRenderState;improvedTransparency:Z"))
    private boolean luciora$selectTransparency(boolean enabled) {
        return RenderSystem.getDevice() instanceof LucioraGpuDevice device && device.supportsHdrPipeline()
            ? device.nativeRenderer().urpUsesOit(enabled) : enabled;
    }

    @WrapOperation(method = "render", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/gui/render/GuiRenderer;render()V"))
    private void luciora$renderUi(GuiRenderer gui, Operation<Void> original) {
        if (RenderSystem.getDevice() instanceof LucioraGpuDevice device && device.isHdrDisplayActive()) {
            var main = ((GameRenderer)(Object)this).mainRenderTarget().getColorTextureView();
            device.renderHdrUi(main, () -> original.call(gui));
        } else {
            original.call(gui);
        }
    }


    @WrapOperation(method = "processBlurEffect", at = @At(value = "INVOKE",
        target = "Lnet/minecraft/client/renderer/PostChain;process(Lcom/mojang/blaze3d/pipeline/RenderTarget;Lcom/mojang/blaze3d/resource/GraphicsResourceAllocator;)V"))
    private void luciora$blurUi(PostChain chain, RenderTarget main, GraphicsResourceAllocator resources, Operation<Void> original) {
        if (RenderSystem.getDevice() instanceof LucioraGpuDevice device) {
            device.processUiEffect(() -> original.call(chain, main, resources));
        } else {
            original.call(chain, main, resources);
        }
    }

    @WrapOperation(method = {"renderItemInHand", "render3dHud"}, at = @At(value = "INVOKE",
        target = "Lcom/mojang/renderpearl/api/commands/CommandEncoder;createRenderPass(Ljava/util/function/Supplier;Lcom/mojang/renderpearl/api/pipeline/RenderPassLayout;Lcom/mojang/renderpearl/api/textures/GpuTextureView;[Lcom/mojang/renderpearl/api/textures/GpuTextureView;)Lcom/mojang/renderpearl/api/commands/RenderPass;"))
    private RenderPass luciora$viewModel(CommandEncoder encoder, Supplier<String> name, RenderPassLayout layout, GpuTextureView color,
                                         GpuTextureView[] additional, Operation<RenderPass> original) {
        if (RenderSystem.getDevice() instanceof LucioraGpuDevice && additional.length == 1) {
            return ScopedValue.where(LucioraGpuDevice.VIEW_MODEL_PROJECTION, hudProjection.getMatrix(new Matrix4f()))
                .call(() -> original.call(encoder, name, layout, color, additional));
        }
        return original.call(encoder, name, layout, color, additional);
    }
}
