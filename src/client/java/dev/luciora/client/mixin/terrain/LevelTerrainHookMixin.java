package dev.luciora.client.mixin.terrain;

import com.mojang.blaze3d.systems.RenderSystem;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.terrain.RetainedTerrain;
import dev.luciora.client.terrain.TerrainCapture;
import java.util.EnumMap;
import java.util.Map;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.ChunkSectionsToRender;
import org.joml.Matrix4fc;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(LevelRenderer.class)
abstract class LevelTerrainHookMixin {
    @Inject(method = "prepareChunkRenders", at = @At("HEAD"), cancellable = true)
    private void luciora$captureSeparate(Matrix4fc modelView, boolean respectTranslucentOrder, CallbackInfoReturnable<ChunkSectionsToRender> cir) {
        if (!TerrainCapture.active())
            return;
        ChunkSectionsToRender placeholder = new ChunkSectionsToRender.DrawSeparate(null, Map.of(), 0, null);
        ((RetainedTerrain.ViewOwner)placeholder).luciora$setViewSource((LevelRenderer)(Object)this, modelView);
        cir.setReturnValue(placeholder);
    }

    @Inject(method = "prepareChunkRendersIndirect", at = @At("HEAD"), cancellable = true)
    private void luciora$captureIndirect(Matrix4fc modelView, boolean respectTranslucentOrder, CallbackInfoReturnable<ChunkSectionsToRender> cir) {
        if (!TerrainCapture.active())
            return;
        ChunkSectionsToRender placeholder = new ChunkSectionsToRender.DrawIndirect(null, new EnumMap<>(ChunkSectionLayer.class), 0, null);
        ((RetainedTerrain.ViewOwner)placeholder).luciora$setViewSource((LevelRenderer)(Object)this, modelView);
        cir.setReturnValue(placeholder);
    }

    @Inject(method = "clearVisibleSections", at = @At("HEAD"))
    private void luciora$clearVisible(CallbackInfo ci) {
        TerrainCapture.bumpVisibleListVersion();
    }

    @Inject(method = {"invalidateCompiledGeometry", "resetLevelRenderData"}, at = @At("HEAD"))
    private void luciora$invalidate(CallbackInfo ci) {
        if (TerrainCapture.active())
            ((LucioraGpuDevice)RenderSystem.getDevice()).retireTerrain();
    }
}
