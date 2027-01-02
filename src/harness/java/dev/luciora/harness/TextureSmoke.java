package dev.luciora.harness;

import com.mojang.blaze3d.font.GlyphBitmap;
import com.mojang.blaze3d.font.GlyphInfo;
import com.mojang.blaze3d.font.UnbakedGlyph;
import com.mojang.blaze3d.platform.NativeImage;
import dev.luciora.rhi.LucioraGpuTexture;
import dev.luciora.rhi.LucioraGpuTextureView;
import java.io.IOException;
import java.io.UncheckedIOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.concurrent.CompletableFuture;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.font.GlyphStitcher;
import net.minecraft.client.gui.font.glyphs.BakedGlyph;
import net.minecraft.client.gui.font.providers.BitmapProvider;
import net.minecraft.client.renderer.texture.CubemapTextureProvider;
import net.minecraft.client.renderer.texture.MissingTextureAtlasSprite;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.renderer.texture.SpriteLoader;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.resources.metadata.animation.AnimationFrame;
import net.minecraft.client.resources.metadata.animation.AnimationMetadataSection;
import net.minecraft.client.resources.metadata.animation.FrameSize;
import net.minecraft.resources.Identifier;
import org.slf4j.LoggerFactory;

/** Deliberately reads in subsequent graphs so a missing upload output cannot be hidden by the test. */
public final class TextureSmoke {
    private TextureSmoke() {}

    public static void verify(Minecraft mc) {
        if (!Boolean.getBoolean("luciora.validation")) return;
        mc.font.width("Luciora 26.4.1 字体");
        int[] counts = new int[2];
        mc.getAtlasManager().forEach((id, atlas) -> {
            counts[0]++;
            counts[1] += verifyAtlas(atlas);
        });
        if (counts[0] < 12) throw new IllegalStateException("Missing vanilla texture atlases: " + counts[0]);
        var overlay = (LucioraGpuTextureView) mc.gameRenderer.overlayTexture().getTextureView();
        var white = ByteBuffer.allocateDirect(4);
        overlay.readback(0, 0, 0, 8, 1, 1, white);
        if (white.getInt(0) != -1 || !overlay.texture().isClosed()) throw new IllegalStateException("Overlay view lifetime or pixels invalid");
        verifyPanorama(mc);
        verifyAnimation(mc);
        verifyGlyphs(mc);
        LoggerFactory.getLogger("LucioraHarness").info("Verified GPU pixels: {} atlases, {} padded mip regions, animated atlas, bitmap glyphs, overlay and 6 panorama faces", counts[0], counts[1]);
    }

    private static void verifyGlyphs(Minecraft mc) {
        var id = Identifier.fromNamespaceAndPath("luciora_harness", "test_font");
        var ascii = Identifier.withDefaultNamespace("font/ascii.png");
        var cells = new int[16][16];
        cells[4][1] = 'A';
        cells[4][2] = 'B';
        var definition = new BitmapProvider.Definition(ascii, 8, 7, cells);
        var resources = mc.getResourceManager();
        try (var glyphs = new GlyphStitcher(mc.getTextureManager(), id);
             var image = NativeImage.read(resources.open(ascii.withPrefix("textures/")))) {
            var stitcher = new UnbakedGlyph.Stitcher() {
                @Override public BakedGlyph stitch(GlyphInfo info, GlyphBitmap bitmap) { return glyphs.stitch(info, bitmap); }
                @Override public BakedGlyph getMissing() { throw new IllegalStateException("Missing test glyph"); }
            };
            try (var provider = definition.unpack().left().orElseThrow().load(resources)) {
                provider.getGlyph('A').bake(stitcher);
                provider.getGlyph('B').bake(stitcher);
            }
            // The bitmap provider and its mapped source are already closed. Both glyphs must survive in adjacent slots.
            var view = (LucioraGpuTextureView) mc.getTextureManager().getTexture(id.withSuffix("/0")).textureView();
            int w = image.getWidth() / 16;
            int h = image.getHeight() / 16;
            int bpp = image.format().components();
            var gpu = ByteBuffer.allocateDirect(w * h * bpp);
            var cpu = image.getPixelBytes();
            for (int i = 0; i < 2; ++i) {
                view.readback(0, 0, i * (w + 1), 0, w, h, gpu);
                for (int y = 0; y < h; ++y) {
                    int offset = ((4 * h + y) * image.getWidth() + (i + 1) * w) * bpp;
                    if (!gpu.slice(y * w * bpp, w * bpp).equals(cpu.slice(offset, w * bpp))) throw new IllegalStateException("Bitmap glyph mismatch: " + i);
                }
            }
        } catch (IOException e) { throw new UncheckedIOException(e); }
    }

    private static void verifyAnimation(Minecraft mc) {
        var id = Identifier.fromNamespaceAndPath("luciora_harness", "test_animation");
        var key = MissingTextureAtlasSprite.getLocation();
        var frames = List.of(new AnimationFrame(1), new AnimationFrame(0));
        var animation = new AnimationMetadataSection(Optional.of(frames), Optional.empty(), Optional.empty(), 2, true);
        try (var atlas = new TextureAtlas(mc.getTextureManager(), id)) {
            var pixels = new NativeImage(2, 4, false);
            for (int y = 0; y < 4; ++y) {
                for (int x = 0; x < 2; ++x) pixels.setPixel(x, y, y < 2 ? 0xff141414 : 0xffc8c8c8);
            }
            var contents = new SpriteContents(key, new FrameSize(2, 2), pixels, Optional.of(animation), List.of(), Optional.empty());
            contents.increaseMipLevel(1);
            var sprite = new TextureAtlasSprite(id, contents, 8, 8, 0, 0, 2) {};
            atlas.upload(new SpriteLoader.Preparations(8, 8, 1, sprite, Map.of(key, sprite), CompletableFuture.completedFuture(null)));
            var view = (LucioraGpuTextureView) atlas.getTexture().textureView();
            var data = ByteBuffer.allocateDirect(8 * 8 * 4);
            int[] sequence = {200, 110, 20, 110, 200};
            for (int tick = 0; tick < sequence.length; ++tick) {
                if (tick > 0) atlas.cycleAnimationFrames();
                int expected = sequence[tick];
                for (int mip = 0; mip <= 1; ++mip) {
                    int size = 8 >> mip;
                    view.readback(mip, 0, 0, 0, size, size, data);
                    for (int y = 0; y < size; ++y) {
                        for (int x = 0; x < size; ++x) {
                            int color = x < (6 >> mip) && y < (6 >> mip) ? expected * 0x01010100 | 255 : 0;
                            if (data.getInt((y * size + x) * 4) != color) throw new IllegalStateException("Animation mismatch at mip " + mip + " expected " + expected);
                        }
                    }
                }
            }
        }
    }

    private static int verifyAtlas(TextureAtlas atlas) {
        var sprite = atlas.missingSprite();
        var images = sprite.contents().byMipLevel;
        int padding = sprite.padding;
        var view = (LucioraGpuTextureView) atlas.getTexture().textureView();
        for (int mip = 0; mip < view.mipLevels(); mip++) {
            int pad = padding >> mip;
            int width = images[mip].getWidth();
            int height = images[mip].getHeight();
            int w = width + pad * 2;
            int h = height + pad * 2;
            var gpu = ByteBuffer.allocateDirect(w * h * 4).order(ByteOrder.nativeOrder());
            view.readback(mip, 0, sprite.getX() >> mip, sprite.getY() >> mip, w, h, gpu);
            var cpu = images[mip].getPixelBytes().order(ByteOrder.nativeOrder());
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    int sx = Math.clamp(x - pad, 0, width - 1);
                    int sy = Math.clamp(y - pad, 0, height - 1);
                    if (gpu.getInt((y * w + x) * 4) != cpu.getInt((sy * width + sx) * 4)) {
                        throw new IllegalStateException("Atlas mismatch " + atlas.location() + " mip " + mip + " at " + x + "," + y);
                    }
                }
            }
        }
        return view.mipLevels();
    }

    private static void verifyPanorama(Minecraft mc) {
        var id = Identifier.withDefaultNamespace("textures/gui/title/background/panorama");
        var cube = (LucioraGpuTexture) mc.getTextureManager().getTexture(id).textureView().texture();
        int width = cube.getWidth(0);
        int height = cube.getHeight(0);
        int bytes = width * height * 4;
        try (var images = new CubemapTextureProvider().prepareState(mc.getResourceManager(), id)) {
            var dst = ByteBuffer.allocateDirect(Math.toIntExact(bytes));
            for (int layer = 0; layer < 6; ++layer) {
                cube.faceView(layer).readback(0, layer, 0, 0, width, height, dst);
                if (!dst.equals(images.image().getPixelBytes().slice(layer * bytes, bytes))) throw new IllegalStateException("Panorama mismatch on face " + layer);
            }
        } catch (IOException e) { throw new UncheckedIOException(e); }
    }
}
