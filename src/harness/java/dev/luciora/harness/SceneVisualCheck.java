package dev.luciora.harness;

import java.awt.image.BufferedImage;
import java.io.IOException;
import java.nio.file.Path;
import java.util.List;
import java.util.Locale;
import javax.imageio.ImageIO;

/**
 * Compare central terrain, extending the fixture area to the armor and sword in phase nine.
 */
public final class SceneVisualCheck {
    private static final String PREFIX = Boolean.getBoolean("luciora.harness.sodium") ? "sodium-" : "";

    private SceneVisualCheck() {
    }

    public static void main(String[] args) throws IOException {
        Path directory = Path.of(args[0]);
        int failures = 0;
        for (String setting : List.of("", "-oit")) {
            failures += compare(directory, setting, "scene");
            if (Boolean.getBoolean("luciora.harness.pbr")) {
                failures += compare(directory, setting, "scene-pbr");
            }
        }
        if (failures != 0) {
            throw new IllegalStateException(failures + " scene comparisons failed");
        }
    }

    private static int compare(Path directory, String setting, String mode) throws IOException {
        int failures = 0;
        for (int phase = 1; phase <= 9; phase++) {
            for (int tick : List.of(15, 26)) {
                String suffix = setting + "-" + phase + "-" + tick + ".png";
                var reference = read(directory.resolve(PREFIX + "reference" + suffix));
                var observed = read(directory.resolve(PREFIX + mode + suffix));
                double difference = difference(reference, observed, phase == 9);
                System.out.printf(Locale.ROOT, "%s oit=%b phase=%d tick=%d mean absolute RGB error=%.3f%n", mode, !setting.isEmpty(), phase, tick, difference);
                // Particles, dropped items and mobs vary between runs. Large changes require visual review.
                if (!(difference < 3.0)) {
                    failures++;
                }
            }
        }
        return failures;
    }

    private static BufferedImage read(Path path) throws IOException {
        BufferedImage image = ImageIO.read(path.toFile());
        if (image == null) {
            throw new IOException("Invalid screenshot " + path);
        }
        return image;
    }

    private static double difference(BufferedImage a, BufferedImage b, boolean equipment) {
        int width = a.getWidth();
        int height = a.getHeight();
        if (width != b.getWidth() || height != b.getHeight()) {
            throw new IllegalArgumentException("Mismatched screenshot dimensions");
        }
        long sum = 0;
        int samples = 0;
        for (int y = height * (equipment ? 25 : 37) / 100; y < height * 80 / 100; y++) {
            for (int x = width * 22 / 100; x < width * (equipment ? 100 : 66) / 100; x++) {
                int first = a.getRGB(x, y);
                int second = b.getRGB(x, y);
                for (int shift = 0; shift < 24; shift += 8) {
                    sum += Math.abs((first >>> shift & 255) - (second >>> shift & 255));
                    samples++;
                }
            }
        }
        return (double) sum / samples;
    }
}
