package dev.raynium.client.mixin.world;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.textures.FilterMode;
import dev.raynium.client.pipeline.WorldOitCollector;
import dev.raynium.client.pipeline.WorldRenderPassScope;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import java.util.function.Supplier;
import net.minecraft.client.renderer.oit.OitRenderPassProvider;
import net.minecraft.client.renderer.oit.OitStage;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(OitRenderPassProvider.class)
abstract class OitWorldPassMixin {
    @Inject(method = "createRenderPass", at = @At("HEAD"), cancellable = true)
    private static void raynium$collectStage(OitStage stage, Supplier<String> label, OitRenderPassProvider.Parameters params,
                                             CallbackInfoReturnable<RenderPass> cir) {
        if (WorldRenderPassScope.collectingOit() && RenderSystem.getDevice() instanceof RayniumGpuDevice device && device.activeWorldMain() != null) {
            var nearest = stage == OitStage.DEPTH_BOUNDS ? null : RenderSystem.getSamplerCache().getClampToEdge(FilterMode.NEAREST);
            cir.setReturnValue(WorldOitCollector.open(device, stage, label, params, RenderSystem::bindDefaultUniforms, nearest));
        }
    }
}
