package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.llamalad7.mixinextras.sugar.Local;
import com.mojang.blaze3d.systems.RenderSystem;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.terrain.SectionRebuildBudget;
import dev.luciora.client.terrain.SectionStateAccess;
import dev.luciora.client.terrain.TerrainCapture;
import dev.luciora.client.terrain.TerrainDrain;
import dev.luciora.diagnostics.TerrainRebuildDelayEvent;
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
    private TerrainRebuildDelayEvent luciora$delay;
    @Unique
    private boolean luciora$sampleSeen;

    @Inject(method = "extract", at = @At("HEAD"))
    private void luciora$beginRebuildSample(CallbackInfo ci) {
        luciora$sampleSeen = false;
    }

    @Inject(method = "extract", at = @At("RETURN"))
    private void luciora$finishRebuildSample(CallbackInfo ci) {
        if (luciora$delay != null && !luciora$sampleSeen) {
            luciora$delay.commit();
            luciora$delay = null;
        }
    }

    @ModifyExpressionValue(method = "extract", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/SectionUpdateTracker$SectionDirtyState;isDirty()Z"))
    private boolean luciora$budgetSectionRebuild(boolean dirty, @Local SectionUpdateTracker.SectionDirtyState state, @Local(argsOnly = true) Camera camera) {
        // Vanilla clears the dirty flag only after taking a region snapshot. Deferred entries remain eligible next frame.
        if (!dirty || !TerrainCapture.active())
            return dirty;
        long node = state.getSectionNode();
        boolean admit = SectionRebuildBudget.allows(levelRenderState.sectionUpdateRenderStates.size(), state.isDirtyFromPlayer(), node, camera.blockPosition());
        if (!admit && luciora$delay == null && !luciora$sampleSeen) {
            luciora$delay = TerrainRebuildDelayEvent.start(node);
            luciora$sampleSeen = true;
        }
        if (luciora$delay != null && luciora$delay.section == node) {
            luciora$sampleSeen = true;
            if (admit) {
                luciora$delay.admitted = true;
                luciora$delay.commit();
                luciora$delay = null;
            } else {
                ++luciora$delay.deferredFrames;
            }
        }
        return admit;
    }

    @Inject(method = "setLevel", at = @At("HEAD"))
    private void luciora$retireWorld(ClientLevel level, CallbackInfo ci) {
        if (luciora$delay != null) {
            luciora$delay.commit();
            luciora$delay = null;
        }
        if (level != null || !TerrainCapture.active())
            return;
        ((LucioraGpuDevice)RenderSystem.getDevice()).retireTerrain();
        var dispatcher = levelRenderer.sectionRenderDispatcher();
        if (dispatcher == null)
            return;
        var area = levelRenderer.viewArea();
        long activeEpoch = TerrainCapture.epoch();
        // The client can keep its view area in the menu. Detach only Luciora's per-section state.
        dispatcher.lock();
        try {
            if (area != null)
                for (var section : ((ViewAreaAccessor)(Object)area).luciora$sections())
                    ((SectionStateAccess)(Object)section).luciora$retireState(activeEpoch);
            ((TerrainDrain.Dispatcher)(Object)dispatcher).luciora$resetVertexAddresses();
        } finally {
            dispatcher.unlock();
        }
    }
}
