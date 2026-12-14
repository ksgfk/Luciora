package dev.luciora.client.terrain;

import dev.luciora.client.mixin.terrain.SpriteContentsAccessor;
import it.unimi.dsi.fastutil.ints.IntList;
import java.util.function.DoubleBinaryOperator;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;

/** Optical averages are computed in linear Rec.709 at atlas reload. */
public final class AtlasOptics {
    private static final float[] LINEAR = new float[256];
    static {
        for (int i = 0; i < LINEAR.length; ++i) {
            float c = i / 255f;
            LINEAR[i] = c <= .04045f ? c / 12.92f : (float)Math.pow((c + .055f) / 1.055f, 2.4);
        }
    }

    private AtlasOptics() {}

    public static float linear(int channel) {
        return LINEAR[channel & 255];
    }

    /** Alpha-weighted diffuse reflectance, stored as square-root RGB8. */
    public static int reflectance(TextureAtlasSprite sprite) {
        var image = ((SpriteContentsAccessor)(Object)sprite.contents()).luciora$originalImage();
        if (image.isClosed()) return -1;
        double r = 0, g = 0, b = 0, weight = 0;
        for (int y = 0; y < image.getHeight(); ++y) {
            for (int x = 0; x < image.getWidth(); ++x) {
                int argb = image.getPixel(x, y);
                int alpha = argb >>> 24;
                r += alpha * linear(argb >> 16);
                g += alpha * linear(argb >> 8);
                b += alpha * linear(argb);
                weight += alpha;
            }
        }
        return packReflectance(r, g, b, weight);
    }

    static int packReflectance(double r, double g, double b, double weight) {
        if (weight <= 0) return -1;
        int red = (int)Math.round(255 * Math.sqrt(r / weight));
        int green = (int)Math.round(255 * Math.sqrt(g / weight));
        int blue = (int)Math.round(255 * Math.sqrt(b / weight));
        return red << 16 | green << 8 | blue;
    }

    // A torch carries both the shaft and the flame. The emission swatch
    // maximizes visible chroma. An uncoloured white core contributes no
    // hue, and the dark shaft carries little luminance. Use the torch for
    // all housings of its flame, including weathered copper lanterns.
    static int flame(TextureAtlasSprite sprite) {
        if (sprite == null) return -1;
        var image = ((SpriteContentsAccessor)(Object)sprite.contents()).luciora$originalImage();
        if (image.isClosed()) return -1;
        float peak = 0;
        int best = 0;
        for (int y = 0; y < image.getHeight(); ++y) {
            for (int x = 0; x < image.getWidth(); ++x) {
                int argb = image.getPixel(x, y);
                float energy = flameEnergy(argb);
                if (energy > peak) {
                    peak = energy;
                    best = argb;
                }
            }
        }
        return peak > 0 ? flameTint(best) : -1;
    }

    static float flameEnergy(int argb) {
        float r = linear(argb >> 16), g = linear(argb >> 8), b = linear(argb);
        float visible = .2126f * r + .7152f * g + .0722f * b;
        float chroma = Math.max(r, Math.max(g, b)) - Math.min(r, Math.min(g, b));
        return visible * chroma * (argb >>> 24);
    }

    static int flameTint(int argb) {
        float r = linear(argb >> 16), g = linear(argb >> 8), b = linear(argb);
        float scale = 255 / Math.max(r, Math.max(g, b));
        return Math.round(r * scale) << 16 | Math.round(g * scale) << 8 | Math.round(b * scale);
    }

    /** Centroid in front-face UV (origin at top left) and equivalent radius in blocks. */
    public record Aperture(float u, float v, float radius) {}

    private static DoubleBinaryOperator luminance(TextureAtlasSprite sprite) {
        var contents = sprite.contents();
        var image = ((SpriteContentsAccessor)(Object)contents).luciora$originalImage();
        if (image.isClosed()) return null;
        int w = contents.width(), h = contents.height();
        int columns = image.getWidth() / w;
        // Static contents in 26.4 report [1] from getUniqueFrames().
        // Only the animated path exposes zero-based image indices.
        var frames = contents.isAnimated() ? contents.getUniqueFrames() : IntList.of(0);
        if (columns == 0 || frames.isEmpty()) return null;
        int count = columns * (image.getHeight() / h);
        for (int i = 0; i < frames.size(); ++i)
            if (frames.getInt(i) < 0 || frames.getInt(i) >= count) return null;
        return (u, v) -> {
            int x = (int)(u * w), y = (int)(v * h);
            double sum = 0;
            for (int i = 0; i < frames.size(); ++i) {
                int frame = frames.getInt(i);
                int pixel = image.getPixel(x + frame % columns * w, y + frame / columns * h);
                sum += (pixel >>> 24) * (.2126 * linear(pixel >> 16) + .7152 * linear(pixel >> 8) + .0722 * linear(pixel));
            }
            return sum / frames.size();
        };
    }

    static Aperture aperture(TextureAtlasSprite lit, TextureAtlasSprite cold) {
        if (lit == null || cold == null) return null;
        var on = luminance(lit);
        var off = luminance(cold);
        if (on == null || off == null) return null;
        int w = Math.max(lit.contents().width(), cold.contents().width());
        int h = Math.max(lit.contents().height(), cold.contents().height());
        return aperture(w, h, (u, v) -> on.applyAsDouble(u, v) - off.applyAsDouble(u, v));
    }

    // Integral(L)^2 / integral(L^2) is the area of a uniform emitter with
    // the same first two luminance moments. Static trim contributes nothing.
    static Aperture aperture(int width, int height, DoubleBinaryOperator difference) {
        double flux = 0, squared = 0, x = 0, y = 0;
        for (int j = 0; j < height; ++j) {
            double v = (j + .5) / height;
            for (int i = 0; i < width; ++i) {
                double u = (i + .5) / width;
                double l = Math.max(0, difference.applyAsDouble(u, v));
                flux += l;
                squared += l * l;
                x += u * l;
                y += v * l;
            }
        }
        if (flux == 0) return null;
        double area = flux * flux / (squared * width * height);
        return new Aperture((float)(x / flux), (float)(y / flux), (float)Math.sqrt(area / Math.PI));
    }

    static int transmission(TextureAtlasSprite sprite, int material) {
        if (sprite == null) return -1;
        var image = ((SpriteContentsAccessor)(Object)sprite.contents()).luciora$originalImage();
        if (image.isClosed()) return -1;
        long red = 0, green = 0, blue = 0;
        for (int y = 0; y < image.getHeight(); ++y) {
            for (int x = 0; x < image.getWidth(); ++x) {
                int t = filter(image.getPixel(x, y), material);
                red += t >> 16;
                green += t >> 8 & 255;
                blue += t & 255;
            }
        }
        long pixels = (long)image.getWidth() * image.getHeight();
        int family = switch (material & 255) {
            case 10 -> 1;
            case 13 -> 2;
            case 23 -> 3;
            default -> 0;
        };
        return family << 24 | (int)((red / pixels << 16) | (green / pixels << 8) | (blue / pixels));
    }

    // The volume stores the spatial average of exp(-sigma) from urpSlabExtinction.
    // Fresnel and travel length depend on the individual light ray.
    static int filter(int argb, int material) {
        double alpha = (argb >>> 24) / 255.0;
        if (alpha < .1) return 0xffffff;
        float r = linear(argb >> 16), g = linear(argb >> 8), b = linear(argb);
        float peak = Math.max(.01f, Math.max(r, Math.max(g, b)));
        return channel(material, 0, r / peak, alpha) << 16 | channel(material, 1, g / peak, alpha) << 8
                | channel(material, 2, b / peak, alpha);
    }

    private static final double[] ICE = { .36, .16, .063 };
    private static final double[] GEL = { .98, .19, .85 };
    private static final double[] HONEY = { .27, .87, 2.32 };

    private static int channel(int material, int channel, float ratio, double alpha) {
        double chroma = Math.max(.015, ratio);
        double survival = switch (material & 255) {
            case 10 -> Math.exp(-ICE[channel]) * Math.pow(chroma, alpha * .5);
            case 13 -> Math.exp(-GEL[channel]) * Math.pow(chroma, .35);
            case 23 -> Math.exp(-HONEY[channel]) * Math.pow(chroma, .28);
            default -> Math.exp(-.19 * alpha - ((material & 512) == 0 ? 0 : 1.8)) * (1 + Math.sqrt(alpha) * (chroma - 1));
        };
        return (int)Math.round(255 * survival);
    }
}
