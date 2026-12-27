package dev.luciora.client.renderpearl;

import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.client.WorldScene;
import dev.luciora.client.rhi.NativeBuffer;
import dev.luciora.client.rhi.NativeTexture;
import dev.luciora.client.terrain.TerrainGate;

import java.lang.foreign.MemorySegment;
import java.lang.reflect.Field;
import java.lang.reflect.Proxy;
import java.util.List;
import java.util.Set;

import org.junit.jupiter.api.Test;

final class MidWorldSubmitTest {
    private static RenderPassDescriptor.Attachment attachment(GpuFormat format) {
        var view = (GpuTextureView) Proxy.newProxyInstance(
            MidWorldSubmitTest.class.getClassLoader(),
            new Class<?>[] {GpuTextureView.class, GpuTexture.class},
            (proxy, method, args) -> switch (method.getName()) {
                case "texture" -> proxy;
                case "getFormat" -> format;
                case "getMipLevels" -> 1;
                case "baseMipLevel" -> 0;
                default -> throw new AssertionError(method);
            });
        return new RenderPassDescriptor.Attachment(view, true, true, null);
    }

    private static MemorySegment commandContents(CommandTape tape) throws Exception {
        Field storageField = CommandTape.class.getDeclaredField("storage");
        storageField.setAccessible(true);
        Object storage = storageField.get(tape);
        Field commandsField = storage.getClass().getDeclaredField("commands");
        commandsField.setAccessible(true);
        CommandTape.Stream stream = (CommandTape.Stream) commandsField.get(storage);
        return stream.contents();
    }

    @Test
    void canvasAbortPreventsLinearPatchingAfterMidWorldSubmit() {
        var color = attachment(GpuFormat.RGBA8_UNORM);
        var depth = attachment(GpuFormat.D32_FLOAT);
        var layout = RenderPassLayout.simple("world", GpuFormat.RGBA8_UNORM, GpuFormat.D32_FLOAT);
        var pass = new RenderPassDescriptor(() -> "world", layout, List.of(color, depth), null);
        var projection = new GpuBufferSlice(null, 0, 64);
        try (var commands = new CommandTape.Stream(64)) {
            var canvas = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            canvas.jitter(42L, new float[16]);
            canvas.begin(pass, commands.reserve(8), false);
            canvas.uniform(projection, commands.reserve(16));
            var before = commands.contents().toArray(JAVA_LONG);
            canvas.abort("mid-world submit");
            canvas.finish(commands.contents());
            assertArrayEquals(before, commands.contents().toArray(JAVA_LONG));
            assertFalse(WorldScene.linearFrame());
        } finally {
            WorldScene.canvasMode(false);
        }
    }

    @Test
    void midWorldSubmitHandsOffOrderedFlagAndSceneContextToContinuationTape() throws Exception {
        try (var tape1 = new CommandTape(null, null);
             var tape2 = new CommandTape(null, null);
             var tape3 = new CommandTape(null, null)) {
            byte[] coreView = new byte[368];
            coreView[0] = 4; // non-zero sentinel inside CoreView payload
            byte[] env = new byte[288];
            env[0] = 7;
            byte[] visibleIds = new byte[8];
            visibleIds[0] = 1;
            visibleIds[4] = 2;

            // Seed tape1 with an active ordered world scene (options = depthViews:2 | rgss:256 | ordered:512 = 770)
            // and SOLID (layer 1) already recorded, while TRANSLUCENT (layer 3) has not drawn yet.
            int initialOptions = 2 | 256 | 512;
            var seed = new CommandTape.WorldContinuation(
                9L, initialOptions, 1000L, 300L, coreView, env, visibleIds,
                new long[0], new NativeBuffer[0], new NativeTexture[0], null, 1 << 1);
            tape1.continueWorld(seed);
            assertTrue(tape1.recordedLayer(1));
            assertFalse(tape1.recordedLayer(3));

            // Mid-world submit BEFORE translucent draw:
            // Tape 1 MUST clear ordered (bit 512) so WorldRenderer::Complete() succeeds;
            // Continuation for Tape 2 MUST retain ordered (bit 512) and managedLayers (layer 1).
            var cont1 = tape1.prepareMidWorldSubmit();
            assertNotNull(cont1);
            var bytes1 = commandContents(tape1);
            assertEquals(26, bytes1.get(JAVA_INT, 0));
            assertEquals(initialOptions & ~512, bytes1.get(JAVA_INT, 16));
            assertEquals(initialOptions, cont1.options);

            tape2.continueWorld(cont1);
            assertTrue(tape2.recordedLayer(1));
            assertFalse(tape2.recordedLayer(3));
            var bytes2 = commandContents(tape2);
            assertEquals(26, bytes2.get(JAVA_INT, 0));
            assertEquals(9L, bytes2.get(JAVA_LONG, 8));
            assertEquals(initialOptions, bytes2.get(JAVA_INT, 16));
            // Tag 3 (SectionDelta) starts at 40 + (8+368) + (8+0) = 424: updates=0, visible=8, removed=0.
            assertEquals(3, bytes2.get(JAVA_INT, 424));
            assertEquals(0, bytes2.get(JAVA_INT, 432));
            assertEquals(8, bytes2.get(JAVA_INT, 436));
            assertEquals(0, bytes2.get(JAVA_INT, 440));
            assertEquals(1, bytes2.get(JAVA_INT, 448));
            assertEquals(2, bytes2.get(JAVA_INT, 452));

            // Now record TRANSLUCENT (layer 3) on Tape 2 and trigger a second mid-world submit:
            // Tape 2 MUST keep ordered (bit 512), while Tape 3 MUST clear ordered (bit 512).
            tape2.recordedTerrain(3);
            assertTrue(tape2.recordedLayer(3));
            var cont2 = tape2.prepareMidWorldSubmit();
            assertNotNull(cont2);
            assertEquals(initialOptions, bytes2.get(JAVA_INT, 16));
            assertEquals(initialOptions & ~512, cont2.options);

            tape3.continueWorld(cont2);
            assertTrue(tape3.recordedLayer(1));
            assertTrue(tape3.recordedLayer(3));
            assertEquals(initialOptions & ~512, commandContents(tape3).get(JAVA_INT, 16));
        }
    }

    @Test
    void commandTapeDeduplicatesSamePassAndScissorButAllowsRepeatedOrSplitScissorDraws() {
        try (var tape = new CommandTape(null, null)) {
            var seed = new CommandTape.WorldContinuation(
                1L, 0, 1000L, 300L, new byte[368], null, new byte[0],
                new long[0], new NativeBuffer[0], new NativeTexture[0], null, 0);
            tape.continueWorld(seed);

            // First SOLID draw in passGen=1 with left scissor (0, 0, 427, 480).
            assertFalse(tape.recordedLayerDraw(1, 1, 0, 0, 427, 480));
            tape.recordedTerrain(1, 1, 0, 0, 427, 480);

            // Second page of the same pass & scissor -> deduplicated.
            assertTrue(tape.recordedLayerDraw(1, 1, 0, 0, 427, 480));

            // Same layer & passGen with a different right scissor -> NOT deduplicated.
            assertFalse(tape.recordedLayerDraw(1, 1, 427, 0, 427, 480));
            tape.recordedTerrain(1, 1, 427, 0, 427, 480);
            assertTrue(tape.recordedLayerDraw(1, 1, 427, 0, 427, 480));

            // Repeated renderLayers pass (passGen=2) with the same scissor -> NOT deduplicated.
            assertFalse(tape.recordedLayerDraw(1, 2, 427, 0, 427, 480));
            // Independent CUTOUT layer (layer 2) unaffected by SOLID.
            assertFalse(tape.recordedLayerDraw(2, 1, 0, 0, 427, 480));
        }
    }

    @Test
    void worldSceneElidedLayersStayFrozenAcrossMidFrameVeto() throws Exception {
        Field activeField = WorldScene.class.getDeclaredField("active");
        Field elidedField = WorldScene.class.getDeclaredField("frameElidedLayers");
        Field vetoField = TerrainGate.class.getDeclaredField("veto");
        Field evidenceField = TerrainGate.class.getDeclaredField("EVIDENCE");
        activeField.setAccessible(true);
        elidedField.setAccessible(true);
        vetoField.setAccessible(true);
        evidenceField.setAccessible(true);

        boolean prevActive = activeField.getBoolean(null);
        int prevElided = elidedField.getInt(null);
        boolean prevVeto = vetoField.getBoolean(null);
        @SuppressWarnings("unchecked")
        var evidence = (Set<String>) evidenceField.get(null);
        var prevEvidence = Set.copyOf(evidence);
        try {
            vetoField.setBoolean(null, false);
            evidence.clear();
            activeField.setBoolean(null, true);
            elidedField.setInt(null, 7);

            // Simulate SOLID triggering a mid-frame partial-scissor veto.
            assertEquals(7, WorldScene.elidedTerrainLayers());
            WorldScene.vetoTerrain("unit-test partial scissor");

            // CUTOUT and TRANSLUCENT later in the same frame MUST still observe the frozen elision mask 7.
            assertEquals(7, WorldScene.elidedTerrainLayers());
            assertFalse(WorldScene.terrainAllowElision());
        } finally {
            activeField.setBoolean(null, prevActive);
            elidedField.setInt(null, prevElided);
            vetoField.setBoolean(null, prevVeto);
            evidence.clear();
            evidence.addAll(prevEvidence);
        }
    }
}
