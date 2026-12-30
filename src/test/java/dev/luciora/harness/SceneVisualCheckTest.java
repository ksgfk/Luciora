package dev.luciora.harness;

import static org.junit.jupiter.api.Assertions.assertDoesNotThrow;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.awt.image.BufferedImage;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import javax.imageio.ImageIO;

import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

final class SceneVisualCheckTest {
    private static void restoreProperty(String key, String previous) {
        if (previous == null) {
            System.clearProperty(key);
        } else {
            System.setProperty(key, previous);
        }
    }

    private static void writeMatchingVanillaScreenshots(Path directory) throws IOException {
        var image = new BufferedImage(10, 10, BufferedImage.TYPE_INT_RGB);
        for (int y = 0; y < 10; y++) {
            for (int x = 0; x < 10; x++) {
                image.setRGB(x, y, 0x336699);
            }
        }
        var bytes = new ByteArrayOutputStream();
        ImageIO.write(image, "png", bytes);
        byte[] png = bytes.toByteArray();
        for (String setting : List.of("", "-oit")) {
            for (int phase = 1; phase <= 9; phase++) {
                for (int tick : List.of(15, 26)) {
                    String suffix = setting + "-" + phase + "-" + tick + ".png";
                    Files.write(directory.resolve("reference" + suffix), png);
                    Files.write(directory.resolve("scene" + suffix), png);
                }
            }
        }
    }

    @Test
    void rejectsObsoleteSodiumSelectorEvenWhenVanillaScreenshotsMatch(@TempDir Path directory) throws IOException {
        writeMatchingVanillaScreenshots(directory);
        String previousSodium = System.getProperty(HarnessMode.SODIUM_PROPERTY);
        String previousPbr = System.getProperty("luciora.harness.pbr");
        try {
            System.clearProperty("luciora.harness.pbr");

            System.clearProperty(HarnessMode.SODIUM_PROPERTY);
            assertDoesNotThrow(() -> SceneVisualCheck.main(new String[] {directory.toString()}));

            System.setProperty(HarnessMode.SODIUM_PROPERTY, "false");
            assertDoesNotThrow(() -> SceneVisualCheck.main(new String[] {directory.toString()}));

            for (String rejected : List.of("true", "TRUE", "", "   ", "1", "yes", "sodium")) {
                System.setProperty(HarnessMode.SODIUM_PROPERTY, rejected);
                assertThrows(IllegalArgumentException.class,
                    () -> SceneVisualCheck.main(new String[] {directory.toString()}),
                    () -> "Expected rejection for -D" + HarnessMode.SODIUM_PROPERTY + "=" + rejected);
            }
        } finally {
            restoreProperty(HarnessMode.SODIUM_PROPERTY, previousSodium);
            restoreProperty("luciora.harness.pbr", previousPbr);
        }
    }

    @Test
    void sceneProbeValidateLaunchRejectsObsoleteSelectorAndLoadedMod() {
        assertDoesNotThrow(() -> SceneProbe.validateLaunch(null, false));
        assertDoesNotThrow(() -> SceneProbe.validateLaunch("false", false));
        assertDoesNotThrow(() -> SceneProbe.validateLaunch("FALSE", false));

        for (String rejected : List.of("true", "TRUE", "", "1", "yes")) {
            assertThrows(IllegalArgumentException.class, () -> SceneProbe.validateLaunch(rejected, false));
        }

        assertThrows(IllegalStateException.class, () -> SceneProbe.validateLaunch(null, true));
        assertThrows(IllegalStateException.class, () -> SceneProbe.validateLaunch("false", true));
    }
}
