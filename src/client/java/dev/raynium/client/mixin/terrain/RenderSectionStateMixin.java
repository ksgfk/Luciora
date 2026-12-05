package dev.raynium.client.mixin.terrain;

import dev.raynium.client.terrain.PayloadOwner;
import dev.raynium.client.terrain.SectionPayload;
import dev.raynium.client.terrain.SectionStateAccess;
import dev.raynium.client.terrain.TerrainCapture;
import net.minecraft.client.renderer.chunk.CompiledSectionMesh;
import net.minecraft.client.renderer.chunk.SectionMesh;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(SectionRenderDispatcher.RenderSection.class)
abstract class RenderSectionStateMixin implements SectionStateAccess {
    @Shadow
    public abstract SectionMesh getSectionMesh();

    @Unique
    private volatile State raynium$state;
    @Unique
    private long raynium$captureGen;
    @Unique
    private int raynium$captureSlot = -1;

    @Override
    public State raynium$state() {
        return raynium$state;
    }
    @Override
    public void raynium$retireState(long activeEpoch) {
        var state = raynium$state;
        if (state != null && state.payload().epoch != activeEpoch)
            raynium$state = null;
        if (getSectionMesh() instanceof PayloadOwner owner)
            raynium$currentPayload(owner, activeEpoch);
    }

    @Unique
    private static SectionPayload raynium$currentPayload(PayloadOwner owner, long activeEpoch) {
        var payload = owner.raynium$payload();
        if (payload != null && payload.epoch != activeEpoch) {
            owner.raynium$payload(null);
            payload.releaseBuffers();
            return null;
        }
        return payload;
    }

    @Override
    public long raynium$captureGen() {
        return raynium$captureGen;
    }
    @Override
    public int raynium$captureSlot() {
        return raynium$captureSlot;
    }
    @Override
    public void raynium$setCaptureSlot(long generation, int slot) {
        raynium$captureGen = generation;
        raynium$captureSlot = slot;
    }

    @Inject(method = "setSectionMesh", at = @At("RETURN"))
    private void raynium$onSetSectionMesh(SectionMesh sectionMesh, CallbackInfoReturnable<SectionMesh> cir) {
        SectionPayload payload = null;
        int mask = 0;
        if (sectionMesh instanceof CompiledSectionMesh && sectionMesh instanceof PayloadOwner owner) {
            payload = raynium$currentPayload(owner, TerrainCapture.epoch());
            if (payload != null) {
                int ready = owner.raynium$readyMask();
                var layers = payload.layers;
                if (layers[0] != null && (ready & 1) != 0)
                    mask |= 1;
                if (layers[1] != null && (ready & (1 << 8)) != 0)
                    mask |= 1 << 8;
                if (layers[2] != null && (ready & (1 << 16)) != 0)
                    mask |= 1 << 16;
            }
        }
        raynium$state = payload == null ? null : new State(payload, mask);
        TerrainCapture.sectionChanged((SectionRenderDispatcher.RenderSection)(Object)this);
    }

    @Inject(method = "reset", at = @At("RETURN"))
    private void raynium$onReset(CallbackInfo ci) {
        raynium$state = null;
        TerrainCapture.sectionChanged((SectionRenderDispatcher.RenderSection)(Object)this);
    }
}
