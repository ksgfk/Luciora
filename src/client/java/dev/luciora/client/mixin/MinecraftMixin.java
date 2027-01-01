package dev.luciora.client.mixin;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.device.GpuBackend;
import com.mojang.renderpearl.api.device.GpuSurface;
import dev.luciora.bridge.LatencyDriver.Pacing;
import dev.luciora.bridge.RuntimeLayouts.PresentResult;
import dev.luciora.client.LucioraClientMod;
import dev.luciora.client.renderpearl.LucioraGpuBackend;
import dev.luciora.client.renderpearl.LucioraGpuSurface;
import net.minecraft.client.DeltaTracker;
import net.minecraft.client.FramerateLimiter;
import net.minecraft.client.Minecraft;
import net.minecraft.util.Util;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Minecraft.class)
abstract class MinecraftMixin {
    @Shadow @Final private GpuSurface windowSurface;
    @Shadow @Final private DeltaTracker.Timer deltaTracker;
    @Shadow private boolean windowSurfaceNeedsReconfiguring;
    @Shadow private int frames;
    @Shadow private static int fps;
    @Shadow private long lastTime;
    @Shadow private long lastNanoTime;
    @Shadow private long frameTimeNs;
    @Shadow protected abstract void pauseIfInactive();
    @Shadow protected abstract void pick(float partialTicks);
    @Unique private boolean luciora$rendering;

    @ModifyExpressionValue(method = "<init>", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/PreferredGraphicsApi;getBackendsToTry()[Lcom/mojang/renderpearl/api/device/GpuBackend;"))
    private GpuBackend[] luciora$backend(GpuBackend[] choices) {
        return new GpuBackend[]{new LucioraGpuBackend(LucioraClientMod.client())};
    }

    @Inject(method = "run", at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/systems/RenderSystem;pollEvents(Lcom/mojang/blaze3d/platform/SDLEventHandler;)V"))
    private void luciora$input(CallbackInfo ci) {
        LucioraClientMod.client().reflex().poll((Minecraft) (Object) this, true);
    }

    @Inject(method = {"doWorldLoad", "disconnect(Lnet/minecraft/client/gui/screens/Screen;ZZ)V"}, at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/systems/RenderSystem;pumpEvents(Lcom/mojang/blaze3d/platform/SDLEventHandler;)V"))
    private void luciora$modal(CallbackInfo ci) {
        LucioraClientMod.client().reflex().poll((Minecraft) (Object) this, false);
    }

    @Inject(method = "showWindow", at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/platform/SDLEventHandler;pumpEvents()V"))
    private void luciora$initial(CallbackInfo ci) {
        LucioraClientMod.client().reflex().poll((Minecraft) (Object) this, false);
    }

    @WrapMethod(method = "renderFrame")
    private void luciora$renderFrame(boolean advance, Operation<Void> original) {
        if (luciora$rendering) return;
        var mc = (Minecraft) (Object) this;
        var surface = (LucioraGpuSurface) windowSurface;
        var reflex = LucioraClientMod.client().reflex();
        var latency = reflex.frames();
        luciora$rendering = true;
        try {
            if (latency != null && !latency.inFrame()) reflex.begin(mc, false);
            long start = Util.getNanos();
            var window = mc.getWindow();
            window.updateFullscreenIfChanged();
            var size = window.queryFramebufferSize();
            boolean hidden = surface.isIconified() || size.width() <= 0 || size.height() <= 0;
            var activePacing = latency != null && latency.inFrame() ? latency.pacing() : null;
            boolean vsync = activePacing != null ? activePacing.vsync() : mc.options.enableVsync().get();
            if (!hidden) {
                surface.updateConfiguration(size.width(), size.height(), vsync, windowSurfaceNeedsReconfiguring);
                windowSurfaceNeedsReconfiguring = false;
            }
            luciora$update(mc, advance);
            if (hidden) {
                surface.notifyHidden();
                if (latency != null) latency.cancel();
            } else {
                long id = latency == null ? 0 : latency.endSimulation();
                var pacing = id != 0 ? latency.pacing() : Pacing.unpaced(vsync);
                var result = luciora$clear(mc, surface, id, pacing, size.width(), size.height(), reflex.flashing());
                if (latency != null) latency.onPresent(surface.surfaceHandle(), result.presented(), result.reflexFallback());
            }
            frameTimeNs = Util.getNanos() - start;
            int limit = mc.getFramerateLimitTracker().getFramerateLimit();
            if (limit < 260 && (latency == null || !latency.skipLimiter(limit))) FramerateLimiter.limitDisplayFPS(limit);
            luciora$updateFps(mc);
        } finally {
            if (latency != null && latency.inFrame()) latency.cancel();
            luciora$rendering = false;
        }
    }

    @Unique
    private void luciora$update(Minecraft mc, boolean advance) {
        // Loading and disconnect loops still need GUI updates and fence callbacks while hidden.
        deltaTracker.advanceRealTime(Util.getMillis());
        pauseIfInactive();
        mc.gui.update(deltaTracker);
        if (mc.isGameLoadFinished() && advance && mc.level != null) {
            mc.level.update();
            mc.gameRenderer.update(deltaTracker);
            pick(deltaTracker.getGameTimeDeltaPartialTick(false));
            mc.level.getChunkSource().flipUpdateTrackingSets();
            var extractor = (LevelExtractorMixin) mc.levelExtractor;
            extractor.luciora$transientBlocks().clear();
            extractor.luciora$mainThreadGizmos().drainGizmos();
            mc.getPerTickGizmos().clear();
            // There is no section compiler in the clear-only pipeline.
            var connection = mc.getConnection();
            Runnable ready = connection == null ? null : connection.getPlayerCompiledSectionCallback();
            if (ready != null) ready.run();
        }
        RenderSystem.executePendingTasks();
        RenderSystem.getDynamicUniforms().reset();
    }

    @Unique
    private PresentResult luciora$clear(Minecraft mc, LucioraGpuSurface surface, long id, Pacing pacing, int width, int height, boolean flash) {
        if (flash) return surface.presentClear(id, pacing, width, height, 1, 1, 1, 1);
        if (mc.gui.overlay() != null) return surface.presentClear(id, pacing, width, height, 0.02f, 0.13f, 0.18f, 1);
        if (mc.level == null) return surface.presentClear(id, pacing, width, height, 0.06f, 0.04f, 0.19f, 1);
        double ticks = mc.level.getGameTime() % 160 + deltaTracker.getGameTimeDeltaPartialTick(false);
        float blend = (float) (0.5 - 0.5 * Math.cos(ticks * Math.PI / 80));
        return surface.presentClear(id, pacing, width, height, 0.035f, 0.22f + blend * 0.28f, 0.09f + blend * 0.55f, 1);
    }

    @Unique
    private void luciora$updateFps(Minecraft mc) {
        frames++;
        long now = Util.getNanos();
        mc.getDebugOverlay().logFrameDuration(now - lastNanoTime);
        lastNanoTime = now;
        long millis = Util.getMillis();
        while (millis >= lastTime + 1000L) {
            fps = frames;
            frames = 0;
            lastTime += 1000L;
        }
    }
}
