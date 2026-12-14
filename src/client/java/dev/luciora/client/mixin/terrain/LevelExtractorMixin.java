package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.llamalad7.mixinextras.sugar.Local;
import com.mojang.blaze3d.systems.RenderSystem;
import dev.luciora.client.pipeline.WorldEnvironment;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.terrain.SectionClimate;
import dev.luciora.client.terrain.SectionRebuildBudget;
import dev.luciora.client.terrain.SectionStateAccess;
import dev.luciora.client.terrain.ShadowSections;
import dev.luciora.client.terrain.TerrainCapture;
import dev.luciora.client.terrain.TerrainDrain;
import dev.luciora.client.terrain.TerrainMaterials;
import dev.luciora.diagnostics.TerrainRebuildDelayEvent;
import it.unimi.dsi.fastutil.objects.ObjectArrayList;
import net.minecraft.client.Camera;
import net.minecraft.client.SectionUpdateTracker;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.chunk.RenderRegionCache;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import net.minecraft.client.renderer.culling.Frustum;
import net.minecraft.client.renderer.extract.LevelExtractor;
import net.minecraft.client.renderer.state.level.LevelRenderState;
import net.minecraft.core.BlockPos;
import net.minecraft.world.level.block.state.BlockState;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.ModifyArg;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(LevelExtractor.class)
abstract class LevelExtractorMixin {
    @Shadow
    @Final
    private LevelRenderState levelRenderState;
    @Shadow
    @Final
    private LevelRenderer levelRenderer;
    @Shadow
    private ClientLevel level;
    @Shadow
    private SectionUpdateTracker sectionUpdateTracker;

    @Unique
    private TerrainRebuildDelayEvent luciora$delay;
    @Unique
    private boolean luciora$sampleSeen;
    @Unique
    private RenderRegionCache luciora$regions;

    @ModifyExpressionValue(method = "extract", at = @At(value = "NEW", target = "net/minecraft/client/renderer/chunk/RenderRegionCache"))
    private RenderRegionCache luciora$shareRegionSnapshots(RenderRegionCache cache) {
        if (TerrainMaterials.current() != null) luciora$regions = cache;
        return cache;
    }

    @Inject(method = "extract", at = @At("HEAD"))
    private void luciora$beginRebuildSample(CallbackInfo ci) {
        luciora$sampleSeen = false;
        luciora$regions = null;
        TerrainMaterials.select(level != null && RenderSystem.getDevice() instanceof LucioraGpuDevice device && device.supportsHdrPipeline());
    }

    @ModifyArg(method = "extract", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/extract/LevelExtractor;extractVisibleEntities(Lnet/minecraft/client/Camera;Lnet/minecraft/client/renderer/culling/Frustum;Lnet/minecraft/client/DeltaTracker;Lnet/minecraft/client/renderer/state/level/LevelRenderState;)V"), index = 1)
    private Frustum luciora$casterFrustum(Frustum view) {
        if (level != null && TerrainCapture.active() && RenderSystem.getDevice() instanceof LucioraGpuDevice device
                && device.rendersShadows())
            return ShadowSections.beginActors(levelRenderer.viewArea(), view);
        ShadowSections.clear();
        return view;
    }

    @ModifyExpressionValue(method = "extractVisibleBlockEntities", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/renderer/LevelRenderer;visibleSections()Lit/unimi/dsi/fastutil/objects/ObjectArrayList;"))
    private ObjectArrayList<SectionRenderDispatcher.RenderSection> luciora$blockEntityCasters(
            ObjectArrayList<SectionRenderDispatcher.RenderSection> visible) {
        return ShadowSections.withBlockEntities(visible);
    }

    @Inject(method = "extract", at = @At("RETURN"))
    private void luciora$finishRebuildSample(CallbackInfo ci, @Local(argsOnly = true) Camera camera) {
        if (level != null && TerrainCapture.active() && RenderSystem.getDevice() instanceof LucioraGpuDevice device
                && device.rendersShadows() && !levelRenderState.renderWireframeTerrain)
            ShadowSections.extract(level, levelRenderer.viewArea(), sectionUpdateTracker, levelRenderState, luciora$regions);
        else
            ShadowSections.clear();
        luciora$regions = null;
        var environment = ((WorldEnvironment.Owner)levelRenderState).luciora$environment();
        if (level != null && RenderSystem.getDevice() instanceof LucioraGpuDevice device && device.supportsHdrPipeline())
            environment.extract(level, camera, levelRenderState, device.nativeRenderer().urpWaterInteractions(),
                    device.nativeRenderer().urpColoredShadows(), device.nativeRenderer().urpWaterReflections());
        else
            environment.clear();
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

    @Inject(method = "setBlockDirty(Lnet/minecraft/core/BlockPos;Lnet/minecraft/world/level/block/state/BlockState;Lnet/minecraft/world/level/block/state/BlockState;)V", at = @At("RETURN"))
    private void luciora$invalidateRoof(BlockPos pos, BlockState before, BlockState after, CallbackInfo ci) {
        if (TerrainMaterials.current() != null && level != null)
            SectionClimate.invalidateExposure(level, sectionUpdateTracker, pos, before, after);
    }

    @Inject(method = "setSectionDirty(IIIZ)V", at = @At("HEAD"))
    private void luciora$invalidateLights(int x, int y, int z, boolean playerChanged, CallbackInfo ci) {
        if (TerrainMaterials.current() != null)
            ((WorldEnvironment.Owner)levelRenderState).luciora$environment().sectionChanged(x, y, z);
    }

    @Inject(method = "setLevel", at = @At("HEAD"))
    private void luciora$retireWorld(ClientLevel level, CallbackInfo ci) {
        if (luciora$delay != null) {
            luciora$delay.commit();
            luciora$delay = null;
        }
        ((WorldEnvironment.Owner)levelRenderState).luciora$environment().clear();
        if (level != null || !TerrainCapture.active())
            return;
        ShadowSections.clear();
        TerrainMaterials.select(false);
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
