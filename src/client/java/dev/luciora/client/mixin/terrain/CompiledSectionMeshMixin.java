package dev.luciora.client.mixin.terrain;

import dev.luciora.client.terrain.PayloadOwner;
import dev.luciora.client.terrain.SectionPayload;
import dev.luciora.client.terrain.TerrainCapture;
import java.util.Map;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.CompiledSectionMesh;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import net.minecraft.client.renderer.chunk.SectionMesh;
import net.minecraft.client.renderer.chunk.TranslucencyPointOfView;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(CompiledSectionMesh.class)
abstract class CompiledSectionMeshMixin implements PayloadOwner {
    @Shadow
    private Map<ChunkSectionLayer, SectionMesh.SectionDraw> draws;
    @Shadow
    public abstract boolean isVertexBufferUploaded(ChunkSectionLayer layer);
    @Shadow
    public abstract boolean isIndexBufferUploaded(ChunkSectionLayer layer);

    @Unique
    private volatile SectionPayload luciora$payload;
    @Unique
    private volatile int luciora$readyMask;

    @Override
    public SectionPayload luciora$payload() {
        return luciora$payload;
    }
    @Override
    public void luciora$payload(SectionPayload payload) {
        luciora$payload = payload;
    }
    @Override
    public int luciora$readyMask() {
        return luciora$readyMask;
    }

    @Unique
    private synchronized void luciora$refreshLayer(ChunkSectionLayer layer) {
        if (this.draws.containsKey(layer) && this.isVertexBufferUploaded(layer) && this.isIndexBufferUploaded(layer)) {
            this.luciora$readyMask |= 1 << (layer.ordinal() * 8);
        }
    }

    @Inject(method = "<init>", at = @At("RETURN"))
    private void luciora$attach(TranslucencyPointOfView pov, SectionCompiler.Results results, long started, CallbackInfo ci) {
        var source = (PayloadOwner)(Object)results;
        var payload = source.luciora$payload();
        source.luciora$payload(null);
        if (payload != null && payload.epoch != TerrainCapture.epoch())
            payload.releaseBuffers();
        else
            luciora$payload = payload;
    }

    @Inject(method = "setVertexBufferUploaded", at = @At("RETURN"))
    private void luciora$onVertexUploaded(ChunkSectionLayer layer, CallbackInfo ci) {
        luciora$refreshLayer(layer);
    }

    @Inject(method = "setIndexBufferUploaded", at = @At("RETURN"))
    private void luciora$onIndexUploaded(ChunkSectionLayer layer, CallbackInfo ci) {
        luciora$refreshLayer(layer);
    }

    @Inject(method = "close", at = @At("HEAD"))
    private void luciora$release(CallbackInfo ci) {
        luciora$readyMask = 0;
        TerrainCapture.removed(luciora$payload);
        luciora$payload = null;
    }
}
