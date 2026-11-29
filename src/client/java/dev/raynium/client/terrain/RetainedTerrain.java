package dev.raynium.client.terrain;

import dev.raynium.bridge.NativeRenderer;
import dev.raynium.bridge.NativeTexture;
import dev.raynium.client.renderpearl.CommandTape;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.texture.TextureAtlas;
import org.joml.Matrix4fc;

public final class RetainedTerrain {
    private TerrainResidency residency;
    private long captureEpoch;
    private long renderEpoch;

    public void retire() {
        if (residency != null)
            residency.reset(0);
        residency = null;
        captureEpoch = renderEpoch = 0;
    }

    public CommandTape.TerrainView capture(LevelRenderer level, NativeRenderer renderer, CommandTape batch, boolean needsDrawIds) {
        var event = batch.measureTerrain();
        long start = event == null ? 0 : System.nanoTime();
        var client = Minecraft.getInstance();
        var game = client.gameRenderer;
        var state = game.gameRenderState();
        TerrainCapture.capture(level, state.levelRenderState.cameraRenderState, state.optionsRenderState, game.useImprovedTransparency(), renderEpoch);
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
        var atlas = (NativeTexture)client.getTextureManager().getTexture(TextureAtlas.LOCATION_BLOCKS).getTexture();
        var light = (NativeTexture)game.lightmap().texture();
        var storage = batch.acquireViewStorage(true);
        CommandTape.TerrainView view;
        try {
            TerrainCapture.drainRemoved(residency.pendingRemovals);
            boolean allowReuse = batch.viewCount() == 0;
            residency.prepare(snapshot, storage, atlas.handle(), light.handle(), allowReuse, needsDrawIds);
            var f = snapshot.frame;
            f.epoch = renderEpoch;
            f.outputSequence = NativeRenderer.nextFrameId();
            f.fadeNowMs = snapshot.fadeNowMs;
            f.fadeDurationMs = snapshot.fadeDurationMs;
            f.flags = (snapshot.rgss ? NativeRenderer.RGSS : 0) | (snapshot.improvedTransparency ? NativeRenderer.IMPROVED_TRANSPARENCY : 0) |
                      (state.levelRenderState.renderWireframeTerrain ? NativeRenderer.WIREFRAME : 0) | residency.reuseFlags();
            view = batch.addPooledView(storage, f, atlas, light);
        } catch (RuntimeException | Error failure) {
            storage.close();
            throw failure;
        }
        var transition = residency.stageCommit();
        batch.onDiscard(transition.rollback());
        if (transition.submitted() != TerrainResidency.NOOP)
            batch.onSubmitted(transition.submitted());
        if (event != null) {
            event.inputPreparation += captured - start;
            event.preparation += System.nanoTime() - captured;
            event.visible += residency.effectiveVisibleCount();
        }
        return view;
    }
    public interface ViewOwner {
        void raynium$setViewSource(LevelRenderer level, Matrix4fc modelView);
        CommandTape.TerrainView raynium$view();
        Matrix4fc raynium$modelView();
    }
}
