package dev.luciora.client.mixin.terrain;

import dev.luciora.bridge.SceneFrameWriter.TerrainUploadPhase;
import dev.luciora.client.SceneResources;
import dev.luciora.diagnostics.SceneTelemetry;
import dev.luciora.client.terrain.GpuWorldScene;
import dev.luciora.client.terrain.SectionGeometry;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.SectionMesh;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSectionBufferSlice;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(SectionRenderDispatcher.class)
abstract class DispatcherMixin {
    @Inject(method = "uploadTerrainBuffersToGpu", at = @At("HEAD"))
    private void luciora$upload(CallbackInfo ci) {
        var observer = SceneTelemetry.frameObserver();
        if (observer != null) {
            observer.uploading();
        }
        SceneResources.terrainUpload(TerrainUploadPhase.POST_WORLD);
        var scene = GpuWorldScene.current();
        if (scene != null) {
            scene.drain((SectionRenderDispatcher) (Object) this);
        }
    }

    @Inject(method = "uploadTerrainBuffersToGpu", at = @At("RETURN"))
    private void luciora$uploaded(CallbackInfo ci) {
        var observer = SceneTelemetry.frameObserver();
        if (observer != null) {
            observer.uploaded();
        }
    }

    @Inject(method = "getRenderSectionSlice", at = @At("HEAD"), cancellable = true)
    private void luciora$slice(SectionMesh mesh, ChunkSectionLayer layer, CallbackInfoReturnable<RenderSectionBufferSlice> ci) {
        if (GpuWorldScene.current() != null && mesh instanceof SectionGeometry.Carrier carrier) {
            var geometry = carrier.luciora$geometry();
            var resident = geometry == null ? null : geometry.resident(layer);
            ci.setReturnValue(resident == null ? null : resident.slice());
        }
    }
}
