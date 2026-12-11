package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import net.minecraft.client.renderer.LevelRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(LevelRenderer.class)
abstract class OitWorldPassMixin {
    @WrapOperation(method = "executeOit", at = @At(value = "INVOKE", target = "Lcom/mojang/renderpearl/api/commands/CommandEncoder;createRenderPass(Lcom/mojang/renderpearl/api/commands/RenderPassDescriptor;)Lcom/mojang/renderpearl/api/commands/RenderPass;"))
    private RenderPass luciora$collect(CommandEncoder encoder, RenderPassDescriptor target, Operation<RenderPass> original) {
        if (RenderSystem.getDevice() instanceof LucioraGpuDevice device && device.activeWorldMain() != null)
            return device.openWorldStage(target);
        return original.call(encoder, target);
    }
}
