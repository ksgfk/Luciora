package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.textures.FilterMode;
import dev.luciora.client.pipeline.WorldOitCollector;
import dev.luciora.client.pipeline.WorldRenderPassScope;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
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
    private static void luciora$collectStage(OitStage stage, Supplier<String> label, OitRenderPassProvider.Parameters params,
                                             CallbackInfoReturnable<RenderPass> cir) {
        if (WorldRenderPassScope.collectingOit() && RenderSystem.getDevice() instanceof LucioraGpuDevice device && device.activeWorldMain() != null) {
            var nearest = stage == OitStage.DEPTH_BOUNDS ? null : RenderSystem.getSamplerCache().getClampToEdge(FilterMode.NEAREST);
            cir.setReturnValue(WorldOitCollector.open(device, stage, params, RenderSystem::bindDefaultUniforms, nearest));
        }
    }
}
