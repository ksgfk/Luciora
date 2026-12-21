package dev.luciora.client.material;

/** Pixels use NativeImage's ABGR integers (RGBA bytes, least significant channel first). */
enum PbrMap {
    NORMAL("_n.png", 1, rgba(128, 128, 255, 255)),
    SPECULAR("_s.png", 2, rgba(217, 0, 10, 0));

    // LabPBR 1.3 Fe, Au, Al, Cr, Cu, Pb, Pt, Ag. Rec.709 luminance of ((n-1)^2+k^2)/((n+1)^2+k^2).
    private static final int[] METAL_F0 = {131, 200, 233, 141, 191, 160, 165, 242};

    final String suffix;
    final int flag;
    final int fill;

    PbrMap(String suffix, int flag, int fill) {
        this.suffix = suffix;
        this.flag = flag;
        this.fill = fill;
    }

    static int rgba(int r, int g, int b, int a) {
        return r | g << 8 | b << 16 | a << 24;
    }

    private static double signed(int value) {
        return Math.max(-1, (value - 128) / 127.0);
    }

    private static int encode(double value) {
        return value <= -1 ? 0 : (int) Math.round(128 + 127 * value);
    }

    private static int normal(double x, double y, double z, int ao, int height) {
        double length = Math.sqrt(x * x + y * y + z * z);
        if (length < 1.0e-10) {
            return rgba(128, 128, ao, height);
        }
        return rgba(encode(x / length), encode(y / length), ao, height);
    }

    int transcode(int pixel, boolean oldPbr) {
        int r = pixel & 255;
        int g = pixel >>> 8 & 255;
        int b = pixel >>> 16 & 255;
        int a = pixel >>> 24;
        if (this == NORMAL) {
            double x = signed(r);
            double y = signed(g);
            if (oldPbr) {
                return normal(x, y, signed(b), 255, a);
            }
            return x * x + y * y > 1 ? normal(x, y, 0, b, a) : pixel;
        }
        if (oldPbr) {
            return rgba(255 - r, g, 10, b);
        }
        // Unknown metals use unit reflectance before albedo tinting. Decode both sentinels before filtering.
        int reflectance = g < 230 ? g : g < 230 + METAL_F0.length ? METAL_F0[g - 230] : 255;
        return rgba(255 - r, g < 230 ? 0 : 255, reflectance, a == 255 ? 0 : (a * 255 + 127) / 254);
    }

    /** Area reduction, or a one-texel footprint (bilinear reconstruction) on magnified axes. */
    int[] resize(int[] pixels, int width, int height, int targetWidth, int targetHeight) {
        if (width == targetWidth && height == targetHeight) {
            return pixels;
        }
        int[] result = new int[Math.multiplyExact(targetWidth, targetHeight)];
        double dx = (double) width / targetWidth;
        double dy = (double) height / targetHeight;
        double rx = Math.max(1, dx) * 0.5;
        double ry = Math.max(1, dy) * 0.5;
        Filter filter = new Filter();
        for (int y = 0; y < targetHeight; y++) {
            double cy = (y + 0.5) * dy;
            for (int x = 0; x < targetWidth; x++) {
                double cx = (x + 0.5) * dx;
                for (int sy = (int) Math.floor(cy - ry); sy < cy + ry; sy++) {
                    int row = Math.clamp(sy, 0, height - 1) * width;
                    double wy = Math.min(sy + 1, cy + ry) - Math.max(sy, cy - ry);
                    for (int sx = (int) Math.floor(cx - rx); sx < cx + rx; sx++) {
                        double wx = Math.min(sx + 1, cx + rx) - Math.max(sx, cx - rx);
                        filter.add(pixels[row + Math.clamp(sx, 0, width - 1)], wx * wy);
                    }
                }
                result[y * targetWidth + x] = filter.finish();
            }
        }
        return result;
    }

    int[][] mipmaps(int[] pixels, int width, int height, int levels) {
        int[][] chain = new int[levels][];
        chain[0] = pixels;
        for (int i = 1; i < levels; i++) {
            int w = Math.max(1, width >> i);
            int h = Math.max(1, height >> i);
            chain[i] = resize(chain[i - 1], Math.max(1, width >> (i - 1)), Math.max(1, height >> (i - 1)), w, h);
        }
        return chain;
    }

    void interpolate(int[] first, int[] second, double fraction, int[] out) {
        Filter filter = new Filter();
        for (int i = 0; i < out.length; i++) {
            filter.add(first[i], 1 - fraction);
            filter.add(second[i], fraction);
            out[i] = filter.finish();
        }
    }

    private final class Filter {
        private double r;
        private double g;
        private double z;
        private double b;
        private double a;
        private double weight;

        void add(int pixel, double w) {
            int red = pixel & 255;
            int green = pixel >>> 8 & 255;
            if (PbrMap.this == NORMAL) {
                double x = signed(red);
                double y = signed(green);
                double xy = x * x + y * y;
                double scale = xy > 1 ? w / Math.sqrt(xy) : w;
                r += x * scale;
                g += y * scale;
                z += Math.sqrt(Math.max(0, 1 - xy)) * w;
            } else {
                r += red * red * w;
                g += green * w;
            }
            b += (pixel >>> 16 & 255) * w;
            a += (pixel >>> 24) * w;
            weight += w;
        }

        int finish() {
            int blue = (int) Math.round(b / weight);
            int alpha = (int) Math.round(a / weight);
            int result = PbrMap.this == NORMAL ? normal(r, g, z, blue, alpha)
                    : rgba((int) Math.round(Math.sqrt(r / weight)), (int) Math.round(g / weight), blue, alpha);
            r = g = z = b = a = weight = 0;
            return result;
        }
    }
}
