package dev.luciora.render.ui;

import com.mojang.blaze3d.vertex.VertexConsumer;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuSampler;
import dev.luciora.bridge.UiLayouts;
import dev.luciora.bridge.UiLayouts.Blend;
import dev.luciora.bridge.UiLayouts.UiFrame;
import dev.luciora.rhi.LucioraGpuTexture;
import dev.luciora.rhi.LucioraGpuTextureView;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.util.Comparator;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.Font;
import net.minecraft.client.gui.GuiPipeline;
import net.minecraft.client.gui.font.TextRenderable;
import net.minecraft.client.gui.navigation.ScreenRectangle;
import net.minecraft.client.gui.render.TextureSetup;
import net.minecraft.client.renderer.state.gui.GlyphRenderState;
import net.minecraft.client.renderer.state.gui.GuiElementRenderState;
import net.minecraft.client.renderer.state.gui.GuiRenderState;
import net.minecraft.resources.Identifier;

/** Main-thread streams reused after the native UI snapshot. Sorting is confined to each vanilla GUI layer. */
public final class UiFrameExtractor implements VertexConsumer, AutoCloseable {
    private static final Identifier PANORAMA = Identifier.withDefaultNamespace("textures/gui/title/background/panorama");
    private static final Comparator<ScreenRectangle> CLIPS = Comparator.comparingInt(ScreenRectangle::top).thenComparingInt(ScreenRectangle::bottom)
            .thenComparingInt(ScreenRectangle::left).thenComparingInt(ScreenRectangle::right);
    private static final Comparator<GuiElementRenderState> ORDER = Comparator.comparing(GuiElementRenderState::scissorArea, Comparator.nullsFirst(CLIPS))
            .thenComparingInt(e -> e.pipeline().getSortKey())
            .thenComparing(GuiElementRenderState::textureSetup, Comparator.nullsFirst(Comparator.comparingInt(TextureSetup::getSortKey)));
    private final Arena arena = Arena.ofConfined();
    private int vertexCapacity = 4096, batchCapacity = 128;
    private MemorySegment vertices = UiLayouts.vertices(arena, vertexCapacity);
    private MemorySegment batches = UiLayouts.batches(arena, batchCapacity);
    private long lastTexture;
    private Blend lastMode;
    private int lastFlags, lastX, lastY, lastRight, lastBottom, firstQuad;
    private int width, height, scale, vertexCount, batchCount, split;

    public UiFrame extract(Minecraft mc, GuiRenderState gui, int w, int h, int guiScale, int blurRadius) {
        width = w;
        height = h;
        scale = guiScale;
        vertexCount = batchCount = split = 0;
        long panorama = 0;
        float spin = 0;
        if (gui.panoramaRenderState != null) {
            var texture = mc.getTextureManager().getTexture(PANORAMA).textureView().texture();
            if (texture instanceof LucioraGpuTexture cube && cube.getDepthOrLayers() == 6) panorama = cube.handle();
            spin = gui.panoramaRenderState.spin();
        }
        gui.forEachText(text -> text.ensurePrepared().visit(new Font.GlyphVisitor() {
            @Override public void acceptRenderable(TextRenderable glyph) {
                gui.addGlyphToCurrentLayer(new GlyphRenderState(text.pose, glyph, text.scissor));
            }
        }));
        gui.sortElements(ORDER);
        gui.forEachElement(this::element, GuiRenderState.TraverseRange.BEFORE_BLUR);
        split = batchCount;
        gui.forEachElement(this::element, GuiRenderState.TraverseRange.AFTER_BLUR);
        return new UiFrame(panorama, spin, blurRadius, split, vertices, vertexCount, batches, batchCount);
    }

    private static Blend blend(GuiPipeline pipeline) {
        if (pipeline == GuiPipeline.MOJANG_LOGO) return Blend.MOJANG_LOGO;
        if (pipeline == GuiPipeline.TEXT_HIGHLIGHT || pipeline == GuiPipeline.NAUSEA_OVERLAY) return Blend.ADDITIVE;
        if (pipeline == GuiPipeline.OPAQUE_TEXTURED_BACKGROUND) return Blend.OPAQUE;
        if (pipeline == GuiPipeline.INVERT || pipeline == GuiPipeline.CROSSHAIR) return Blend.INVERT;
        return Blend.TRANSLUCENT;
    }

    // The fixed sampler table uses the same address mode on both axes and samples only the base mip.
    static int samplerFlags(GpuSampler sampler) {
        if (sampler == null) return 0;
        return (sampler.getAddressModeU() == AddressMode.REPEAT ? UiLayouts.REPEAT : 0)
                | (sampler.getMagFilter() == FilterMode.LINEAR ? UiLayouts.LINEAR : 0);
    }

    private void element(GuiElementRenderState element) {
        var clip = element.scissorArea();
        int x = 0, y = 0, right = width, bottom = height;
        if (clip != null) {
            x = Math.clamp((long) clip.left() * scale, 0, width);
            y = Math.clamp((long) clip.top() * scale, 0, height);
            right = Math.clamp((long) clip.right() * scale, 0, width);
            bottom = Math.clamp((long) clip.bottom() * scale, 0, height);
            if (right <= x || bottom <= y) return;
        }
        var setup = element.textureSetup();
        long handle = 0;
        int flags = 0;
        if (setup != null && setup.texure0() != null) {
            if (!(setup.texure0() instanceof LucioraGpuTextureView view) || view.handle() == 0) return;
            handle = view.handle();
            flags = samplerFlags(setup.sampler0());
            if (view.texture().getFormat() == GpuFormat.R8_UNORM) flags |= UiLayouts.GRAYSCALE;
        }
        int start = vertexCount;
        element.buildVertices(this);
        if (vertexCount == start) return;
        if (vertexCount % 4 != 0) throw new IllegalStateException("Expected GUI quads");
        Blend mode = blend(element.pipeline());
        if (batchCount > split && lastTexture == handle && lastMode == mode && lastFlags == flags
                && lastX == x && lastY == y && lastRight == right && lastBottom == bottom) {
            UiLayouts.writeQuadCount(batches, batchCount - 1, vertexCount / 4 - firstQuad);
            return;
        }
        if (batchCount == batchCapacity) {
            batchCapacity = Math.multiplyExact(batchCapacity, 2);
            batches = UiLayouts.batches(arena, batchCapacity).copyFrom(batches);
        }
        lastTexture = handle;
        lastMode = mode;
        lastFlags = flags;
        lastX = x;
        lastY = y;
        lastRight = right;
        lastBottom = bottom;
        firstQuad = start / 4;
        UiLayouts.writeBatch(batches, batchCount++, handle, x, y, right - x, bottom - y, firstQuad, (vertexCount - start) / 4, mode, flags);
    }

    @Override public void close() { arena.close(); }

    @Override public VertexConsumer addVertex(float x, float y, float z) {
        if (vertexCount == vertexCapacity) {
            vertexCapacity = Math.multiplyExact(vertexCapacity, 2);
            vertices = UiLayouts.vertices(arena, vertexCapacity).copyFrom(vertices);
        }
        UiLayouts.writeVertex(vertices, vertexCount++, x * scale, y * scale);
        return this;
    }

    @Override public VertexConsumer setColor(int color) {
        return setColor(color >> 16 & 255, color >> 8 & 255, color & 255, color >>> 24);
    }

    @Override public VertexConsumer setColor(int r, int g, int b, int a) {
        UiLayouts.writeColor(vertices, vertexCount - 1, r | g << 8 | b << 16 | a << 24);
        return this;
    }

    @Override public VertexConsumer setUv(float u, float v) {
        UiLayouts.writeUv(vertices, vertexCount - 1, u, v);
        return this;
    }

    @Override public VertexConsumer setUv1(int u, int v) { return this; }
    @Override public VertexConsumer setUv2(int u, int v) { return this; }
    @Override public VertexConsumer setUv3(float u, float v) { return this; }
    @Override public VertexConsumer setNormal(float x, float y, float z) { return this; }
    @Override public VertexConsumer setLineWidth(float value) { return this; }
}
