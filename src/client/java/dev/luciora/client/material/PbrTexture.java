package dev.luciora.client.material;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.List;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.client.SceneResources;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import org.lwjgl.system.MemoryUtil;

/** Render-thread owner of one optional companion and its reusable upload buffer. */
final class PbrTexture implements AutoCloseable {
    private record Region(int x, int y, int width, int height, int padding, PbrSprite sprite) {
    }

    private final GpuTexture texture;
    private final List<Region> animated = new ArrayList<>();
    private ByteBuffer staging;

    PbrTexture(PbrMap map, GpuTexture block) {
        texture = RenderSystem.getDevice().createTexture("Luciora " + map,
                GpuTexture.USAGE_COPY_DST | GpuTexture.USAGE_TEXTURE_BINDING, GpuFormat.RGBA8_UNORM,
                block.getWidth(0), block.getHeight(0), 1, block.getMipLevels());
        try {
            clear(map.fill);
        } catch (RuntimeException | Error failure) {
            close();
            throw failure;
        }
    }

    long id() {
        return SceneResources.id(texture);
    }

    private ByteBuffer buffer(int pixels) {
        int bytes = Math.multiplyExact(pixels, Integer.BYTES);
        if (staging == null || staging.capacity() < bytes) {
            ByteBuffer larger = MemoryUtil.memAlloc(bytes).order(ByteOrder.LITTLE_ENDIAN);
            MemoryUtil.memFree(staging);
            staging = larger;
        }
        return staging.clear().limit(bytes);
    }

    private void clear(int fill) {
        // Reuse a strip across all mips, including the plate under sprites without a companion.
        int pixels = Math.min(1 << 18, Math.multiplyExact(texture.getWidth(0), texture.getHeight(0)));
        ByteBuffer data = buffer(pixels);
        for (int i = 0; i < pixels; i++) {
            data.putInt(i * Integer.BYTES, fill);
        }
        var encoder = RenderSystem.getDevice().createCommandEncoder();
        for (int level = 0; level < texture.getMipLevels(); level++) {
            int w = texture.getWidth(level);
            int h = texture.getHeight(level);
            int rows = pixels / w;
            for (int y = 0; y < h; y += rows) {
                int count = Math.min(h - y, rows);
                encoder.writeToTexture(texture, buffer(w * count), level, 0, 0, y, w, count);
            }
        }
    }

    void add(TextureAtlasSprite base, PbrSprite sprite) {
        // getX/getY point to the outer rectangle. Vanilla extends the edge texels up to this boundary.
        int padding = Math.round(base.getU0() * texture.getWidth(0)) - base.getX();
        Region region = new Region(base.getX(), base.getY(), base.contents().width(), base.contents().height(), padding, sprite);
        upload(region, sprite.first());
        if (sprite.animated()) {
            animated.add(region);
        }
    }

    void tick() {
        for (int i = 0; i < animated.size(); i++) {
            Region region = animated.get(i);
            int[][] frame = region.sprite.tick();
            if (frame != null) {
                upload(region, frame);
            }
        }
    }

    private void upload(Region region, int[][] levels) {
        CommandEncoder encoder = RenderSystem.getDevice().createCommandEncoder();
        for (int level = 0; level < levels.length; level++) {
            int width = region.width >> level;
            int height = region.height >> level;
            int padding = region.padding >> level;
            int w = width + 2 * padding;
            int h = height + 2 * padding;
            ByteBuffer data = buffer(Math.multiplyExact(w, h));
            padded(data, levels[level], width, height, padding);
            encoder.writeToTexture(texture, data, level, 0, region.x >> level, region.y >> level, w, h);
        }
    }

    static void padded(ByteBuffer data, int[] pixels, int width, int height, int padding) {
        int offset = 0;
        for (int y = -padding; y < height + padding; y++) {
            int start = Math.clamp(y, 0, height - 1) * width;
            for (int x = -padding; x < width + padding; x++) {
                data.putInt(offset, pixels[start + Math.clamp(x, 0, width - 1)]);
                offset += Integer.BYTES;
            }
        }
    }

    GpuTexture texture() {
        return texture;
    }

    @Override
    public void close() {
        MemoryUtil.memFree(staging);
        staging = null;
        texture.close();
    }
}
