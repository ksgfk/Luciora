package dev.luciora.render.atlas;

import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.device.GpuDevice;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.bridge.AtlasBridge;
import dev.luciora.bridge.AtlasLayouts;
import dev.luciora.rhi.LucioraForwardingGpuDevice;
import dev.luciora.rhi.LucioraGpuTexture;
import it.unimi.dsi.fastutil.ints.Int2ObjectMaps;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import java.util.function.Supplier;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.renderer.texture.TextureResources;

public final class AtlasUploader {
    private final AtlasBridge bridge;
    private final Map<TextureAtlas, List<TextureAtlasSprite>> animations = new IdentityHashMap<>();

    public AtlasUploader(AtlasBridge bridge) { this.bridge = bridge; }

    public GpuTexture create(GpuDevice device, Supplier<String> name, int usage, int w, int h, int mips, Supplier<GpuTexture> vanilla) {
        if (device instanceof LucioraForwardingGpuDevice gpu) return gpu.createAtlasTexture(name.get(), usage, w, h, mips);
        return vanilla.get();
    }

    public SpriteContents.AnimationState clock(TextureResources texture, TextureAtlasSprite sprite, Supplier<SpriteContents.AnimationState> vanilla) {
        if (!(texture.texture() instanceof LucioraGpuTexture)) return vanilla.get();
        // Retain vanilla tick/dirty semantics without creating staging buffers and a texture per animation frame.
        var contents = sprite.contents();
        return contents.new AnimationState(contents.animatedTexture, Int2ObjectMaps.emptyMap(), new GpuBufferSlice[0]);
    }

    public void initial(TextureAtlas atlas, TextureResources texture, List<TextureAtlasSprite> sprites, List<SpriteContents.AnimationState> clocks, Runnable vanilla) {
        if (!(texture.texture() instanceof LucioraGpuTexture target)) {
            vanilla.run();
            return;
        }
        var animated = sprites.stream().filter(TextureAtlasSprite::isAnimated).toList();
        if (animated.size() != clocks.size()) throw new IllegalStateException("Unmatched atlas animation state");
        blit(target, sprites, clocks, true);
        animations.put(atlas, animated);
    }

    public void animate(TextureAtlas atlas, TextureResources texture, List<SpriteContents.AnimationState> clocks, Runnable vanilla) {
        if (!(texture.texture() instanceof LucioraGpuTexture target)) {
            vanilla.run();
            return;
        }
        var sprites = animations.get(atlas);
        if (sprites != null && !sprites.isEmpty()) blit(target, sprites, clocks, false);
    }

    public void clear(TextureAtlas atlas) { animations.remove(atlas); }

    private void blit(LucioraGpuTexture target, List<TextureAtlasSprite> entries, List<SpriteContents.AnimationState> clocks, boolean clear) {
        if (!target.managed()) throw new IllegalStateException("Atlas unavailable");
        try (var arena = Arena.ofConfined()) {
            var data = AtlasLayouts.allocate(arena, entries.size());
            for (int mip = 0; mip < target.getMipLevels(); ++mip) {
                int count = 0;
                int animated = 0;
                for (var sprite : entries) {
                    var clock = sprite.isAnimated() ? clocks.get(animated++) : null;
                    if (!clear && !clock.needsToDraw()) continue;
                    write(data, count++, sprite, clock, mip);
                }
                if (clear || count != 0) bridge.blitAtlas(target.handle(), mip, clear, data, count);
            }
        }
    }

    private static void write(MemorySegment data, int index, TextureAtlasSprite sprite, SpriteContents.AnimationState clock, int mip) {
        var contents = sprite.contents();
        var image = contents.byMipLevel[mip];
        if (image.format().components() != 4) throw new IllegalArgumentException("Expected RGBA sprite");
        int w = contents.width() >> mip, h = contents.height() >> mip, stride = image.getWidth();
        int current = 0, next = 0, progress = 0;
        if (clock != null) {
            var animation = contents.animatedTexture;
            var frames = animation.frames;
            var frame = frames.get(clock.frame);
            current = frame.index();
            next = frames.get((clock.frame + 1) % frames.size()).index();
            if (animation.interpolateFrames) progress = (int) ((float) clock.subFrame / frame.time() * 1000);
        }
        int columns = stride / w;
        AtlasLayouts.writeSprite(data, index, image.getPointer(), Math.multiplyExact(stride, image.getHeight()), stride,
                current / columns * h * stride + current % columns * w, next / columns * h * stride + next % columns * w,
                sprite.getX() >> mip, sprite.getY() >> mip, w, h, sprite.padding >> mip, progress);
    }
}
