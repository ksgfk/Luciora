package dev.luciora.client.mixin.terrain;

import dev.luciora.client.terrain.PayloadOwner;
import dev.luciora.client.terrain.SectionPayload;
import dev.luciora.client.terrain.SectionStateAccess;
import dev.luciora.client.terrain.TerrainCapture;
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
    private volatile State luciora$state;
    @Unique
    private long luciora$captureGen;
    @Unique
    private int luciora$captureSlot = -1;

    @Override
    public State luciora$state() {
        return luciora$state;
    }
    @Override
    public void luciora$retireState(long activeEpoch) {
        var state = luciora$state;
        if (state != null && state.payload().epoch != activeEpoch)
            luciora$state = null;
        if (getSectionMesh() instanceof PayloadOwner owner)
            luciora$currentPayload(owner, activeEpoch);
    }

    @Unique
    private static SectionPayload luciora$currentPayload(PayloadOwner owner, long activeEpoch) {
        var payload = owner.luciora$payload();
        if (payload != null && payload.epoch != activeEpoch) {
            owner.luciora$payload(null);
            payload.releaseBuffers();
            return null;
        }
        return payload;
    }

    @Override
    public long luciora$captureGen() {
        return luciora$captureGen;
    }
    @Override
    public int luciora$captureSlot() {
        return luciora$captureSlot;
    }
    @Override
    public void luciora$setCaptureSlot(long generation, int slot) {
        luciora$captureGen = generation;
        luciora$captureSlot = slot;
    }

    @Inject(method = "setSectionMesh", at = @At("RETURN"))
    private void luciora$onSetSectionMesh(SectionMesh sectionMesh, CallbackInfoReturnable<SectionMesh> cir) {
        SectionPayload payload = null;
        int mask = 0;
        if (sectionMesh instanceof CompiledSectionMesh && sectionMesh instanceof PayloadOwner owner) {
            payload = luciora$currentPayload(owner, TerrainCapture.epoch());
            if (payload != null) {
                int ready = owner.luciora$readyMask();
                var layers = payload.layers;
                if (layers[0] != null && (ready & 1) != 0)
                    mask |= 1;
                if (layers[1] != null && (ready & (1 << 8)) != 0)
                    mask |= 1 << 8;
                if (layers[2] != null && (ready & (1 << 16)) != 0)
                    mask |= 1 << 16;
            }
        }
        luciora$state = payload == null ? null : new State(payload, mask);
        TerrainCapture.sectionChanged((SectionRenderDispatcher.RenderSection)(Object)this);
    }

    @Inject(method = "reset", at = @At("RETURN"))
    private void luciora$onReset(CallbackInfo ci) {
        luciora$state = null;
        TerrainCapture.sectionChanged((SectionRenderDispatcher.RenderSection)(Object)this);
    }
}
