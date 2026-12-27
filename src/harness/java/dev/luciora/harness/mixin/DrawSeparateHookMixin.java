package dev.luciora.harness.mixin;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.pipeline.IndexType;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.oit.OitStage;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(targets = "net.minecraft.client.renderer.chunk.ChunkSectionsToRender$DrawSeparate")
abstract class DrawSeparateHookMixin {
    @Inject(method = "render", at = @At("HEAD"))
    private void lucioraHarness$conflict(ChunkSectionLayer layer, RenderPass renderPass, GpuBuffer defaultIndexBuffer,
                                         IndexType defaultIndexType, boolean improvedFog, boolean cloudsInFog,
                                         boolean wireframe, OitStage oitStage, boolean hasWaterMask, CallbackInfo ci) {
    }
}
