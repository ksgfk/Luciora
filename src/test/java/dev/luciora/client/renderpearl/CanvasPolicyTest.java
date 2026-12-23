package dev.luciora.client.renderpearl;

import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.lang.reflect.Proxy;
import java.util.List;

import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.BlendFunction;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.client.WorldScene;
import org.junit.jupiter.api.Test;

final class CanvasPolicyTest {
    private static RenderPassDescriptor.Attachment attachment(GpuFormat format) {
        var view = (GpuTextureView) Proxy.newProxyInstance(CanvasPolicyTest.class.getClassLoader(),
                new Class<?>[]{GpuTextureView.class, GpuTexture.class}, (proxy, method, args) -> switch (method.getName()) {
                    case "texture" -> proxy;
                    case "getFormat" -> format;
                    case "getMipLevels" -> 1;
                    case "baseMipLevel" -> 0;
                    default -> throw new AssertionError(method);
                });
        return new RenderPassDescriptor.Attachment(view, true, true, null);
    }

    @Test
    void discardedDrawCannotRedirectReusedCommandBytes() {
        var color = attachment(GpuFormat.RGBA8_UNORM);
        var depth = attachment(GpuFormat.D32_FLOAT);
        var layout = RenderPassLayout.simple("world", GpuFormat.RGBA8_UNORM, GpuFormat.D32_FLOAT);
        var pass = new RenderPassDescriptor(() -> "world", layout, List.of(color, depth), null);
        var projection = new GpuBufferSlice(null, 0, 64);
        try (var commands = new CommandTape.Stream(64)) {
            var canvas = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            canvas.jitter(42, new float[16]);
            canvas.begin(pass, commands.reserve(8), false);
            long checkpoint = commands.position();
            canvas.uniform(projection, commands.reserve(16));
            canvas.discardDrawGroup();
            commands.truncate(checkpoint);
            commands.append(16).fill((byte) 0x5A);
            canvas.begin(pass, commands.reserve(8), false);
            var original = commands.contents().toArray(JAVA_LONG);
            canvas.finish(commands.contents());
            assertArrayEquals(original, commands.contents().toArray(JAVA_LONG));
            assertFalse(WorldScene.linearFrame());

            var next = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            next.jitter(42, new float[16]);
            next.begin(pass, 0, false);
            next.uniform(projection, checkpoint);
            next.finish(commands.contents());
            assertEquals(28, commands.contents().get(JAVA_INT, 0));
            assertEquals(42, commands.contents().get(JAVA_LONG, checkpoint));
        } finally {
            WorldScene.canvasMode(false);
        }
    }

    @Test
    void translatesClipCoordinatesAndPreservesOriginalProjection() {
        float[] matrices = new float[48];
        matrices[11] = -1;
        matrices[15] = 1;
        matrices[8] = 0.25F;
        var shifted = CanvasPolicy.shift(matrices, 0.125F, -0.25F);
        assertEquals(16, shifted.length);
        assertEquals(0.125F, shifted[8]);
        assertEquals(0.25F, shifted[9]);
        assertEquals(0.125F, shifted[12]);
        assertEquals(-0.25F, shifted[13]);
        assertEquals(0.25F, matrices[8]);
        assertEquals(0, matrices[9]);
    }

    @Test
    void excludesDestinationDependentNonlinearBlends() {
        assertTrue(CanvasPolicy.blend(null));
        assertTrue(CanvasPolicy.blend(BlendFunction.ADDITIVE));
        assertTrue(CanvasPolicy.blend(BlendFunction.TRANSLUCENT));
        assertFalse(CanvasPolicy.blend(BlendFunction.INVERT));
    }
}
