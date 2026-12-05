package dev.raynium.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.llamalad7.mixinextras.sugar.Local;
import com.mojang.blaze3d.systems.RenderSystem;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import dev.raynium.client.terrain.SectionRebuildBudget;
import dev.raynium.client.terrain.SectionStateAccess;
import dev.raynium.client.terrain.TerrainCapture;
import dev.raynium.client.terrain.TerrainDrain;
import dev.raynium.diagnostics.TerrainRebuildDelayEvent;
import net.minecraft.client.Camera;
import net.minecraft.client.SectionUpdateTracker;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.extract.LevelExtractor;
import net.minecraft.client.renderer.state.level.LevelRenderState;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(LevelExtractor.class)
abstract class LevelExtractorMixin {
    @Shadow
    @Final
    private LevelRenderState levelRenderState;
    @Shadow
    @Final
    private LevelRenderer levelRenderer;

    @Unique
    private TerrainRebuildDelayEvent raynium$delay;
    @Unique
    private boolean raynium$sampleSeen;

    @Inject(method = "extract", at = @At("HEAD"))
    private void raynium$beginRebuildSample(CallbackInfo ci) {
        raynium$sampleSeen = false;
    }

    @Inject(method = "extract", at = @At("RETURN"))
    private void raynium$finishRebuildSample(CallbackInfo ci) {
        if (raynium$delay != null && !raynium$sampleSeen) {
            raynium$delay.commit();
            raynium$delay = null;
        }
    }

    @ModifyExpressionValue(method = "extract", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/SectionUpdateTracker$SectionDirtyState;isDirty()Z"))
    private boolean raynium$budgetSectionRebuild(boolean dirty, @Local SectionUpdateTracker.SectionDirtyState state, @Local(argsOnly = true) Camera camera) {
        // Vanilla clears the dirty flag only after taking a region snapshot. Deferred entries remain eligible next frame.
        if (!dirty || !TerrainCapture.active())
            return dirty;
        long node = state.getSectionNode();
        boolean admit = SectionRebuildBudget.allows(levelRenderState.sectionUpdateRenderStates.size(), state.isDirtyFromPlayer(), node, camera.blockPosition());
        if (!admit && raynium$delay == null && !raynium$sampleSeen) {
            raynium$delay = TerrainRebuildDelayEvent.start(node);
            raynium$sampleSeen = true;
        }
        if (raynium$delay != null && raynium$delay.section == node) {
            raynium$sampleSeen = true;
            if (admit) {
                raynium$delay.admitted = true;
                raynium$delay.commit();
                raynium$delay = null;
            } else {
                ++raynium$delay.deferredFrames;
            }
        }
        return admit;
    }

    @Inject(method = "setLevel", at = @At("HEAD"))
    private void raynium$retireWorld(ClientLevel level, CallbackInfo ci) {
        if (raynium$delay != null) {
            raynium$delay.commit();
            raynium$delay = null;
        }
        if (level != null || !TerrainCapture.active())
            return;
        ((RayniumGpuDevice)RenderSystem.getDevice()).retireTerrain();
        var dispatcher = levelRenderer.sectionRenderDispatcher();
        if (dispatcher == null)
            return;
        var area = levelRenderer.viewArea();
        long activeEpoch = TerrainCapture.epoch();
        // The client can keep its view area in the menu. Detach only Raynium's per-section state.
        dispatcher.lock();
        try {
            if (area != null)
                for (var section : ((ViewAreaAccessor)(Object)area).raynium$sections())
                    ((SectionStateAccess)(Object)section).raynium$retireState(activeEpoch);
            ((TerrainDrain.Dispatcher)(Object)dispatcher).raynium$resetVertexAddresses();
        } finally {
            dispatcher.unlock();
        }
    }
}
