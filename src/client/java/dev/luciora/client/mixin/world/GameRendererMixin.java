package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import dev.luciora.client.WorldScene;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import net.minecraft.client.gui.render.GuiRenderer;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.Projection;
import net.minecraft.client.renderer.ProjectionMatrixBuffer;
import net.minecraft.client.renderer.state.OptionsRenderState;
import org.joml.Matrix4f;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(GameRenderer.class)
abstract class GameRendererMixin {
    @WrapOperation(method = "render", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/gui/render/GuiRenderer;render()V"))
    private void luciora$screen(GuiRenderer gui, Operation<Void> original) {
        if (RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device) {
            var main = ((GameRenderer)(Object)this).mainRenderTarget();
            device.screen(main.getColorTextureView(), () -> original.call(gui));
        } else {
            original.call(gui);
        }
    }

    @WrapOperation(method = "renderLevel", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/ProjectionMatrixBuffer;getBuffer(Lorg/joml/Matrix4f;)Lcom/mojang/renderpearl/api/buffers/GpuBufferSlice;"))
    private GpuBufferSlice luciora$projection(ProjectionMatrixBuffer buffer, Matrix4f matrix, Operation<GpuBufferSlice> original) {
        GpuBufferSlice slice = original.call(buffer, matrix);
        WorldScene.projection(matrix, slice);
        return slice;
    }

    @WrapOperation(method = "render3dHud", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/ProjectionMatrixBuffer;getBuffer(Lnet/minecraft/client/renderer/Projection;)Lcom/mojang/renderpearl/api/buffers/GpuBufferSlice;"))
    private GpuBufferSlice luciora$hand(ProjectionMatrixBuffer buffer, Projection projection, Operation<GpuBufferSlice> original) {
        GpuBufferSlice slice = original.call(buffer, projection);
        WorldScene.hand(projection.getMatrix(new Matrix4f()), slice);
        return slice;
    }

    @WrapOperation(method = "useImprovedTransparency", at = @At(value = "FIELD", target = "Lnet/minecraft/client/renderer/state/OptionsRenderState;improvedTransparency:Z"))
    private boolean luciora$lockedTransparency(OptionsRenderState state, Operation<Boolean> original) {
        if (RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device) {
            return device.lockedImprovedTransparency();
        }
        return original.call(state);
    }

    @Inject(method = "renderLevel", at = @At("RETURN"))
    private void luciora$finish(CallbackInfo ci) {
        WorldScene.finish();
    }
}
