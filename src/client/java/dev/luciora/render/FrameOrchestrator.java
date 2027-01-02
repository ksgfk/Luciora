package dev.luciora.render;

import com.mojang.blaze3d.platform.FramerateLimitTracker.FramerateThrottleReason;
import com.mojang.blaze3d.systems.RenderSystem;
import dev.luciora.bridge.FrameLayouts.PresentResult;
import dev.luciora.bridge.NativeRuntime;
import dev.luciora.latency.LatencyController;
import dev.luciora.render.ui.UiFrameExtractor;
import dev.luciora.rhi.LucioraGpuSurface;
import java.util.Deque;
import net.minecraft.client.FramerateLimiter;
import net.minecraft.client.Minecraft;
import net.minecraft.gizmos.SimpleGizmoCollector;
import net.minecraft.util.Util;

/** Coordinates the simulation, pending uploads, UI extraction and synchronous presentation on the device thread. */
public final class FrameOrchestrator implements AutoCloseable {
    public interface LevelAccess {
        Deque<?> luciora$transientBlocks();
        SimpleGizmoCollector luciora$mainThreadGizmos();
    }

    private final NativeRuntime runtime;
    private final LatencyController controller;
    private final UiFrameExtractor ui = new UiFrameExtractor();
    private boolean rendering;

    FrameOrchestrator(NativeRuntime runtime, LatencyController controller) {
        this.runtime = runtime;
        this.controller = controller;
    }

    void poll(Minecraft mc, boolean normal) {
        controller.poll(normal, () -> begin(mc, true));
    }

    private boolean begin(Minecraft mc, boolean input) {
        var frames = controller.frames();
        if (frames == null || !frames.active() || frames.inFrame()) return false;
        var tracker = mc.getFramerateLimitTracker();
        controller.begin(tracker.getThrottleReason() != FramerateThrottleReason.NONE, tracker.isHeavilyThrottled(), mc.isWindowActive(),
                tracker.getFramerateLimit(), mc.options.enableVsync().get(), input);
        return frames.inFrame();
    }

    public void render(Minecraft mc, boolean advance) {
        if (rendering) return;
        var surface = (LucioraGpuSurface) mc.windowSurface();
        var latency = controller.frames();
        rendering = true;
        try {
            begin(mc, false);
            long start = Util.getNanos();
            var window = mc.getWindow();
            window.updateFullscreenIfChanged();
            var size = window.queryFramebufferSize();
            boolean hidden = surface.isIconified() || size.width() <= 0 || size.height() <= 0;
            var activePacing = latency != null && latency.inFrame() ? latency.pacing() : null;
            boolean vsync = activePacing != null ? activePacing.vsync() : mc.options.enableVsync().get();
            if (!hidden) {
                surface.updateConfiguration(size.width(), size.height(), vsync, mc.windowSurfaceNeedsReconfiguring);
                mc.windowSurfaceNeedsReconfiguring = false;
            }
            update(mc, advance);
            if (hidden) {
                surface.notifyHidden();
            } else {
                if (latency == null || latency.endSimulation() == 0) runtime.frames().beginRedraw(surface.surfaceHandle(), vsync);
                var result = present(mc, surface, size.width(), size.height(), controller.flashing());
                surface.submitted();
                if (latency != null) latency.onPresent(surface.surfaceHandle(), result.presented(), result.reflexFallback());
            }
            mc.frameTimeNs = Util.getNanos() - start;
            int limit = mc.getFramerateLimitTracker().getFramerateLimit();
            if (limit < 260 && (latency == null || !latency.skipLimiter(limit))) FramerateLimiter.limitDisplayFPS(limit);
            updateFps(mc);
        } finally {
            if (latency != null && latency.inFrame()) latency.cancel();
            runtime.frames().cancel();
            rendering = false;
        }
    }

    private static void update(Minecraft mc, boolean advance) {
        // Loading and disconnect loops still need GUI updates and fence callbacks while hidden.
        mc.deltaTracker.advanceRealTime(Util.getMillis());
        mc.pauseIfInactive();
        mc.gui.update(mc.deltaTracker);
        if (mc.isGameLoadFinished() && advance && mc.level != null) {
            mc.level.update();
            mc.gameRenderer.update(mc.deltaTracker);
            mc.pick(mc.deltaTracker.getGameTimeDeltaPartialTick(false));
            mc.level.getChunkSource().flipUpdateTrackingSets();
            var extractor = (LevelAccess) (Object) mc.levelExtractor;
            extractor.luciora$transientBlocks().clear();
            extractor.luciora$mainThreadGizmos().drainGizmos();
            mc.getPerTickGizmos().clear();
            // The UI renderer has no world section compiler.
            var connection = mc.getConnection();
            Runnable ready = connection == null ? null : connection.getPlayerCompiledSectionCallback();
            if (ready != null) ready.run();
        }
        RenderSystem.executePendingTasks();
        RenderSystem.getDynamicUniforms().reset();
    }

    private PresentResult present(Minecraft mc, LucioraGpuSurface surface, int width, int height, boolean flash) {
        if (flash) return runtime.frames().submit(width, height, 1, 1, 1, 1, surface.forceRecreate());
        var state = mc.gameRenderer.gameRenderState();
        var window = state.windowRenderState;
        window.width = width;
        window.height = height;
        window.guiScale = mc.getWindow().getGuiScale();
        window.appropriateLineWidth = mc.getWindow().getAppropriateLineWidth();
        window.isMinimized = false;
        mc.options.extractRenderState(state.optionsRenderState);
        var gui = state.guiRenderState;
        try {
            mc.gui.extractRenderState(mc.deltaTracker, false, mc.isGameLoadFinished());
            runtime.ui().submit(ui.extract(mc, gui, width, height, window.guiScale, state.optionsRenderState.menuBackgroundBlurriness));
            var color = gui.clearColorOverride;
            if (mc.level != null && color.w == 0) {
                double ticks = mc.level.getGameTime() % 160 + mc.deltaTracker.getGameTimeDeltaPartialTick(false);
                float blend = (float) (0.5 - 0.5 * Math.cos(ticks * Math.PI / 80));
                color.set(0.035f, 0.22f + blend * 0.28f, 0.09f + blend * 0.55f, 1);
            }
            return runtime.frames().submit(width, height, color.x, color.y, color.z, color.w, surface.forceRecreate());
        } finally {
            gui.reset();
        }
    }

    private static void updateFps(Minecraft mc) {
        mc.frames++;
        long now = Util.getNanos();
        mc.getDebugOverlay().logFrameDuration(now - mc.lastNanoTime);
        mc.lastNanoTime = now;
        long millis = Util.getMillis();
        while (millis >= mc.lastTime + 1000L) {
            Minecraft.fps = mc.frames;
            mc.frames = 0;
            mc.lastTime += 1000L;
        }
    }

    @Override public void close() { ui.close(); }
}
