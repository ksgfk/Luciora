package dev.luciora.render.ui;

import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import dev.luciora.rhi.LucioraGpuSampler;
import java.util.OptionalDouble;
import net.minecraft.client.gui.GuiPipeline;
import net.minecraft.client.gui.navigation.ScreenRectangle;
import net.minecraft.client.gui.render.TextureSetup;
import net.minecraft.client.renderer.state.gui.ColoredRectangleRenderState;
import net.minecraft.client.renderer.state.gui.GuiRenderState;
import org.joml.Matrix3x2f;
import org.junit.jupiter.api.Test;

import static dev.luciora.bridge.UiLayoutProbe.batch;
import static dev.luciora.bridge.UiLayoutProbe.vertex;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertSame;

class UiFrameExtractorTest {
    private static ColoredRectangleRenderState quad(ScreenRectangle clip) {
        return new ColoredRectangleRenderState(GuiPipeline.DEFAULT, TextureSetup.noTexture(), new Matrix3x2f().translate(1, 2),
                1, 2, 10, 10, 0xaa112233, 0xff000000, clip);
    }

    @Test
    void samplerUsesUAddressAndMagnificationFilter() {
        var repeat = new LucioraGpuSampler(AddressMode.REPEAT, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.LINEAR, 1, OptionalDouble.of(0));
        var clamped = new LucioraGpuSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.REPEAT, FilterMode.LINEAR, FilterMode.NEAREST, 1, OptionalDouble.empty());
        assertEquals(3, UiFrameExtractor.samplerFlags(repeat));
        assertEquals(0, UiFrameExtractor.samplerFlags(clamped));
        assertEquals(0, UiFrameExtractor.samplerFlags(null));
    }

    @Test
    void clipsInPhysicalPixelsAndBreaksBatchesAtBlur() {
        var gui = new GuiRenderState();
        try (var extractor = new UiFrameExtractor()) {
            var element = quad(new ScreenRectangle(-4, 3, 14, 20));
            gui.addGuiElement(element);
            gui.addGuiElement(element);
            gui.nextStratum();
            gui.blurBeforeThisStratum();
            gui.addGuiElement(element);
            gui.addGuiElement(quad(new ScreenRectangle(9, 5, 2, 4)));
            var ui = extractor.extract(null, gui, 25, 30, 3, 5);
            assertEquals(2, ui.batchCount());
            assertEquals(1, ui.blurSplit());
            assertEquals(12, ui.vertexCount());
            var first = batch(ui, 0);
            assertEquals(0, first.x());
            assertEquals(9, first.y());
            assertEquals(25, first.width());
            assertEquals(21, first.height());
            assertEquals(2, first.quadCount());
            assertEquals(2, batch(ui, 1).firstQuad());
            assertEquals(1, batch(ui, 1).quadCount());
            assertEquals(6, vertex(ui, 0).x());
            assertEquals(12, vertex(ui, 0).y());
            assertEquals(0xaa332211, vertex(ui, 0).color());
            gui.reset();
            assertEquals(0, extractor.extract(null, gui, 25, 30, 3, 0).batchCount());
        }
    }

    @Test
    void reusesBuffersUntilDeviceShutdown() {
        var gui = new GuiRenderState();
        var extractor = new UiFrameExtractor();
        var first = extractor.extract(null, gui, 100, 100, 1, 0);
        try (extractor) {
            var second = extractor.extract(null, gui, 100, 100, 1, 0);
            assertSame(first.vertices(), second.vertices());
            assertSame(first.batches(), second.batches());
        }
        assertFalse(first.vertices().scope().isAlive());
        assertFalse(first.batches().scope().isAlive());
    }

    @Test
    void streamGrowthPreservesEarlierQuads() {
        var gui = new GuiRenderState();
        for (int i = 0; i < 1100; ++i) {
            gui.nextStratum();
            gui.addGuiElement(quad(new ScreenRectangle(i % 2, 0, 20, 20)));
        }
        try (var extractor = new UiFrameExtractor()) {
            var ui = extractor.extract(null, gui, 100, 100, 2, 0);
            assertEquals(1100, ui.batchCount());
            assertEquals(4400, ui.vertexCount());
            assertEquals(0xaa332211, vertex(ui, 0).color());
            assertEquals(1099, batch(ui, 1099).firstQuad());
            assertEquals(0xff000000, vertex(ui, 4398).color());
        }
    }
}
