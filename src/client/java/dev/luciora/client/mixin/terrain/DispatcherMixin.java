package dev.luciora.client.mixin.terrain;

import dev.luciora.bridge.SceneFrameWriter.TerrainUploadPhase;
import dev.luciora.client.SceneResources;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(SectionRenderDispatcher.class)
abstract class DispatcherMixin {
    @Inject(method = "uploadTerrainBuffersToGpu", at = @At("HEAD"))
    private void luciora$upload(CallbackInfo ci) {
        SceneResources.terrainUpload(TerrainUploadPhase.POST_WORLD);
    }
}
