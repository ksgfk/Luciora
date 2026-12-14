package dev.luciora.client.terrain;

import dev.luciora.client.mixin.terrain.SpriteContentsAccessor;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;

/** Classifies mineral and host texels once per atlas generation. No auxiliary atlas or mask texture. */
final class OrePalette {
    private OrePalette() {}

    static int axis(String id) {
        if (id.contains("coal_ore")) return 1;
        if (id.contains("quartz_ore")) return 2;
        if (id.contains("lapis_ore") || id.contains("diamond_ore")) return 3;
        if (id.contains("iron_ore") || id.contains("redstone_ore")) return 4;
        if (id.contains("gold_ore")) return 5;
        if (id.contains("emerald_ore")) return 6;
        return 7;
    }

    // Keep the axis in sync with urpMineral. Copper has warm and oxidized flecks,
    // whereas nether gold needs a green-blue contrast to reject red netherrack.
    static int coordinate(int argb, int axis) {
        float r = AtlasOptics.linear(argb >> 16), g = AtlasOptics.linear(argb >> 8), b = AtlasOptics.linear(argb);
        float y = .2126f * r + .7152f * g + .0722f * b;
        float value = switch (axis) {
            case 1 -> 1 - y;
            case 2 -> y;
            case 3 -> b - r;
            case 4 -> r - b;
            case 5 -> g - b;
            case 6 -> g - r;
            default -> Math.max(r, Math.max(g, b)) - Math.min(r, Math.min(g, b));
        };
        return (int)Math.round(255 * Math.sqrt(Math.max(0, value)));
    }

    static int measure(String id, TextureAtlasSprite sprite) {
        var image = ((SpriteContentsAccessor)(Object)sprite.contents()).luciora$originalImage();
        if (image.isClosed()) return 0;
        int axis = axis(id);
        int[] bins = new int[256];
        for (int y = 0; y < image.getHeight(); ++y) {
            for (int x = 0; x < image.getWidth(); ++x) {
                int pixel = image.getPixel(x, y);
                if ((pixel >>> 24) >= 128) ++bins[coordinate(pixel, axis)];
            }
        }
        return fit(bins, axis);
    }

    // Otsu's maximum between-class variance. Retain both class centres so
    // mipmapped boundaries interpolate continuously between rock and metal.
    static int fit(int[] bins, int axis) {
        long total = 0, sum = 0;
        for (int i = 0; i < bins.length; ++i) {
            total += bins[i];
            sum += (long)bins[i] * i;
        }
        long left = 0, partial = 0;
        double best = 0;
        int result = 0;
        for (int i = 0; i < bins.length; ++i) {
            left += bins[i];
            partial += (long)bins[i] * i;
            if (left == 0 || left == total) continue;
            double a = (double)partial / left, b = (double)(sum - partial) / (total - left);
            double score = (b - a) * (b - a) * left * (total - left);
            if (score > best && Math.round(a) < Math.round(b)) {
                result = 0x80000000 | axis << 16 | (int)Math.round(b) << 8 | (int)Math.round(a);
                best = score;
            }
        }
        return result;
    }
}
