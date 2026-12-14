package dev.luciora.client.terrain;

import dev.luciora.bridge.NativeRenderer;
import dev.luciora.client.renderpearl.CommandTape;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.LevelRenderer;
import org.joml.Matrix4fc;

public final class RetainedTerrain {
    private TerrainResidency residency;
    private long captureEpoch;
    private long renderEpoch;

    /** Queue the epoch boundary even when the menu submits no subsequent terrain views. */
    public void retire(NativeRenderer renderer, CommandTape tape) {
        if (renderEpoch != 0) {
            var empty = tape.acquireViewStorage(true);
            empty.begin(0, 0, 0, 0, 0);
            var frame = new NativeRenderer.Frame();
            frame.epoch = renderer.nextEpoch();
            frame.outputSequence = NativeRenderer.nextFrameId();
            tape.addPooledView(empty, frame);
        }
        retire();
    }

    public void retire() {
        if (residency != null)
            residency.reset(0);
        residency = null;
        captureEpoch = renderEpoch = 0;
    }

    /** An empty view delivers removals even when the client replaces the world draw. */
    public void drainClosed(CommandTape batch) {
        if (residency == null) {
            TerrainCapture.releaseUnresidentRemovals();
            return;
        }
        TerrainCapture.drainRemoved(residency.pendingRemovals);
        if (residency.pendingRemovals.isEmpty() && !residency.trimLowUse(0)) return;
        var storage = batch.acquireViewStorage(true);
        try {
            residency.prepare(TerrainCapture.idleBuffer(), storage);
            var frame = new NativeRenderer.Frame();
            frame.epoch = renderEpoch;
            frame.outputSequence = NativeRenderer.nextFrameId();
            batch.addPooledView(storage, frame);
        } catch (RuntimeException | Error failure) {
            storage.close();
            throw failure;
        }
        trackTransition(batch);
    }

    private void trackTransition(CommandTape batch) {
        var transition = residency.stageCommit();
        batch.onDiscard(transition.rollback());
        if (transition.submitted() != TerrainResidency.NOOP)
            batch.onSubmitted(transition.submitted());
    }

    public CommandTape.TerrainView capture(LevelRenderer level, NativeRenderer renderer, CommandTape batch, boolean needsDrawIds) {
        var event = batch.measureTerrain();
        long start = event == null ? 0 : System.nanoTime();
        var client = Minecraft.getInstance();
        var game = client.gameRenderer;
        var state = game.gameRenderState();
        TerrainCapture.capture(level, state.levelRenderState.cameraRenderState, state.optionsRenderState, game.useImprovedTransparency(), renderEpoch, event);
        long captured = event == null ? 0 : System.nanoTime();
        var snapshot = TerrainCapture.snapshot();
        if (snapshot == null)
            throw new IllegalStateException("Terrain preparation requires a current projection");
        if (captureEpoch != snapshot.epoch) {
            retire();
            residency = new TerrainResidency();
            captureEpoch = snapshot.epoch;
            renderEpoch = renderer.nextEpoch();
            residency.reset(renderEpoch);
        }
        var storage = batch.acquireViewStorage(true);
        CommandTape.TerrainView view;
        try {
            TerrainCapture.drainRemoved(residency.pendingRemovals);
            boolean allowReuse = batch.viewCount() == 0;
            residency.prepare(snapshot, storage, allowReuse, needsDrawIds);
            if (residency.uploadBytes != 0)
                TerrainCapture.uploaded();
            var f = snapshot.frame;
            f.epoch = renderEpoch;
            f.outputSequence = NativeRenderer.nextFrameId();
            f.fadeNowMs = snapshot.fadeNowMs;
            f.fadeDurationMs = snapshot.fadeDurationMs;
            f.flags = (snapshot.rgss ? NativeRenderer.RGSS : 0) | (snapshot.improvedTransparency ? NativeRenderer.IMPROVED_TRANSPARENCY : 0) |
                      (snapshot.shadowStart < snapshot.count ? NativeRenderer.TERRAIN_CASTERS : 0) |
                      (state.levelRenderState.renderWireframeTerrain ? NativeRenderer.WIREFRAME : 0) | residency.reuseFlags();
            view = batch.addPooledView(storage, f);
        } catch (RuntimeException | Error failure) {
            storage.close();
            throw failure;
        }
        trackTransition(batch);
        if (event != null) {
            event.inputPreparation += captured - start;
            event.preparation += System.nanoTime() - captured;
            event.idleUploadPoolBytes = DirectUploadPool.pooledBytes();
            event.visible += residency.effectiveVisibleCount();
        }
        return view;
    }
    public interface ViewOwner {
        void luciora$setViewSource(LevelRenderer level, Matrix4fc modelView);
        CommandTape.TerrainView luciora$view();
        Matrix4fc luciora$modelView();
    }
}
