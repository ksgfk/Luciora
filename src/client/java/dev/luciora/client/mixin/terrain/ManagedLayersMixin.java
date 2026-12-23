package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import dev.luciora.client.WorldScene;
import dev.luciora.client.terrain.GpuWorldScene;
import it.unimi.dsi.fastutil.objects.ObjectArrayList;
import it.unimi.dsi.fastutil.objects.ObjectListIterator;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSection;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(LevelRenderer.class)
abstract class ManagedLayersMixin {
    @Unique private static final ChunkSectionLayer[][] luciora$layers = {
        ChunkSectionLayer.values(),
        {ChunkSectionLayer.CUTOUT, ChunkSectionLayer.TRANSLUCENT},
        {ChunkSectionLayer.SOLID, ChunkSectionLayer.TRANSLUCENT},
        {ChunkSectionLayer.TRANSLUCENT},
        {ChunkSectionLayer.SOLID, ChunkSectionLayer.CUTOUT},
        {ChunkSectionLayer.CUTOUT},
        {ChunkSectionLayer.SOLID},
        {}
    };
    @Unique private int luciora$readyLayers;

    @Inject(method = "clearVisibleSections", at = @At("HEAD"))
    private void luciora$invalidate(CallbackInfo ci) {
        var scene = GpuWorldScene.current();
        if (scene != null) {
            scene.invalidateVisibility();
        }
    }

    @WrapOperation(method = "extractSectionDrawGroups", at = @At(value = "INVOKE",
            target = "Lit/unimi/dsi/fastutil/objects/ObjectArrayList;iterator()Lit/unimi/dsi/fastutil/objects/ObjectListIterator;"))
    private ObjectListIterator<RenderSection> luciora$draws(ObjectArrayList<RenderSection> visible,
                                                         Operation<ObjectListIterator<RenderSection>> original) {
        var scene = GpuWorldScene.current();
        return original.call(scene != null && (WorldScene.elidedTerrainLayers() & 3) == 3 ? scene.drawSections(visible) : visible);
    }

    @Inject(method = "extractSectionDrawGroups", at = @At("HEAD"))
    private void luciora$start(CallbackInfoReturnable<Integer> ci) {
        luciora$readyLayers = 0;
    }

    @WrapOperation(method = "extractSectionDrawGroups", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/renderer/chunk/ChunkSectionLayer;values()[Lnet/minecraft/client/renderer/chunk/ChunkSectionLayer;"))
    private ChunkSectionLayer[] luciora$remaining(Operation<ChunkSectionLayer[]> original) {
        int mask = WorldScene.elidedTerrainLayers();
        return mask == 0 ? original.call() : luciora$layers[mask & luciora$readyLayers];
    }

    // Keep one valid draw per managed layer for the original atlas, lightmap and pass bindings.
    // A mesh without an uploaded slice never reaches this call and cannot suppress later draws.
    @WrapOperation(method = "extractSectionDrawGroups", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/renderer/chunk/ChunkSectionLayer;vertexBufferFaceSize()I"))
    private int luciora$ready(ChunkSectionLayer layer, Operation<Integer> original) {
        if (layer == ChunkSectionLayer.SOLID) {
            luciora$readyLayers |= 1;
        } else if (layer == ChunkSectionLayer.CUTOUT) {
            luciora$readyLayers |= 2;
        } else if (layer == ChunkSectionLayer.TRANSLUCENT) {
            luciora$readyLayers |= 4;
        }
        return original.call(layer);
    }
}
