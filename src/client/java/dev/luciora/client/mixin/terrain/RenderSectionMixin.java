package dev.luciora.client.mixin.terrain;

import dev.luciora.client.terrain.SectionGeometry;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.CompiledSectionMesh;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(SectionRenderDispatcher.RenderSection.class)
abstract class RenderSectionMixin {
    @Shadow @Final private SectionRenderDispatcher this$0;

    @Inject(method = "vertexBufferUploadCallback", at = @At("HEAD"))
    private void luciora$vertex(CompiledSectionMesh mesh, ChunkSectionLayer layer, CallbackInfo ci) {
        SectionGeometry.uploaded(this$0, mesh, layer);
    }

    @Inject(method = "indexBufferUploadCallback", at = @At("HEAD"))
    private void luciora$index(CompiledSectionMesh mesh, ChunkSectionLayer layer, boolean resort, CallbackInfo ci) {
        SectionGeometry.uploaded(this$0, mesh, layer);
    }
}
