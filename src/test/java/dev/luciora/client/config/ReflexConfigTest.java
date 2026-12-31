package dev.luciora.client.config;

import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import dev.luciora.client.reflex.ReflexMode;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

class ReflexConfigTest {
    @Test
    void defaultConfigIsInMemoryOnly() {
        ReflexConfig config = new ReflexConfig();
        assertEquals(ReflexMode.OFF, config.mode());
        assertEquals(ReflexOverlayMode.OFF, config.overlay());
        assertFalse(config.flash());
        assertFalse(config.pcl());

        config.setMode(ReflexMode.ON_BOOST);
        config.setOverlay(ReflexOverlayMode.STATS);
        config.setFlash(true);
        config.save();

        assertEquals(ReflexMode.ON_BOOST, config.mode());
        assertEquals(ReflexOverlayMode.STATS, config.overlay());
        assertTrue(config.flash());
        assertThrows(NullPointerException.class, () -> config.setMode(null));
        assertThrows(NullPointerException.class, () -> config.setOverlay(null));
    }

    @Test
    void loadCreatesJsonFileAndPersistsUpdates(@TempDir Path tempDir) throws IOException {
        Path file = tempDir.resolve("nested/luciora-reflex.json");
        ReflexConfig created = ReflexConfig.load(file);
        assertTrue(Files.isRegularFile(file));
        assertEquals(ReflexMode.OFF, created.mode());
        assertEquals(ReflexOverlayMode.OFF, created.overlay());
        assertFalse(created.flash());
        assertFalse(created.pcl());

        created.setMode(ReflexMode.ON_BOOST);
        created.setOverlay(ReflexOverlayMode.CHART);
        created.setFlash(true);
        created.save();

        JsonObject raw = JsonParser.parseString(Files.readString(file, StandardCharsets.UTF_8)).getAsJsonObject();
        assertEquals("ON_BOOST", raw.get("mode").getAsString());
        assertEquals("CHART", raw.get("overlay").getAsString());
        assertFalse(raw.has("chart"));
        assertTrue(raw.get("flash").getAsBoolean());
        assertFalse(raw.get("pcl").getAsBoolean());

        ReflexConfig reloaded = ReflexConfig.load(file);
        assertEquals(ReflexMode.ON_BOOST, reloaded.mode());
        assertEquals(ReflexOverlayMode.CHART, reloaded.overlay());
        assertTrue(reloaded.flash());
        assertFalse(reloaded.pcl());
    }

    @Test
    void legacyChartMigratesOnSaveAndOverlayTakesPrecedence(@TempDir Path tempDir) throws IOException {
        Path file = tempDir.resolve("legacy.json");
        for (boolean chart : new boolean[]{false, true}) {
            Files.writeString(file, "{\"chart\":" + chart + "}");
            ReflexConfig config = ReflexConfig.load(file);
            assertEquals(chart ? ReflexOverlayMode.CHART : ReflexOverlayMode.OFF, config.overlay());
            config.save();
            assertFalse(JsonParser.parseString(Files.readString(file)).getAsJsonObject().has("chart"));
            assertEquals(config.overlay(), ReflexConfig.load(file).overlay());
        }
        Files.writeString(file, """
                {"chart":true,"overlay":"stats"}
                """);
        ReflexConfig config = ReflexConfig.load(file);
        assertEquals(ReflexOverlayMode.STATS, config.overlay());
        for (ReflexOverlayMode mode : ReflexOverlayMode.values()) {
            config.setOverlay(mode);
            config.save();
            assertEquals(mode, ReflexConfig.load(file).overlay());
        }
    }

    @Test
    void restartTracksOnlyChangesFromStartupPcl(@TempDir Path tempDir) {
        Path file = tempDir.resolve("pcl.json");
        ReflexConfig config = ReflexConfig.load(file);
        assertFalse(config.startupPcl());
        config.setMode(ReflexMode.ON);
        config.setOverlay(ReflexOverlayMode.CHART);
        config.setFlash(true);
        assertFalse(config.isRestartRequired());
        config.setPcl(true);
        config.save();
        assertTrue(config.isRestartRequired());
        assertFalse(config.startupPcl());
        ReflexConfig restarted = ReflexConfig.load(file);
        assertTrue(restarted.startupPcl());
        assertFalse(restarted.isRestartRequired());
        restarted.setPcl(false);
        assertTrue(restarted.isRestartRequired());
        restarted.setPcl(true);
        assertFalse(restarted.isRestartRequired());
    }

    @Test
    void loadFallsBackToOffForUnknownMode(@TempDir Path tempDir) throws IOException {
        Path file = tempDir.resolve("invalid-mode.json");
        Files.writeString(file, """
                {"mode": "turbo", "chart": true, "flash": false, "pcl": true}
                """, StandardCharsets.UTF_8);

        ReflexConfig config = ReflexConfig.load(file);
        assertEquals(ReflexMode.OFF, config.mode());
        assertEquals(ReflexOverlayMode.CHART, config.overlay());
        assertFalse(config.flash());
        assertTrue(config.pcl());
    }

    @Test
    void loadParsesModeCaseInsensitively(@TempDir Path tempDir) throws IOException {
        Path file = tempDir.resolve("lower.json");
        Files.writeString(file, """
                {"mode": "on_boost"}
                """, StandardCharsets.UTF_8);

        ReflexConfig config = ReflexConfig.load(file);
        assertEquals(ReflexMode.ON_BOOST, config.mode());
    }

    @Test
    void loadHandlesMalformedJsonAndWrongFieldTypes(@TempDir Path tempDir) throws IOException {
        Path malformed = tempDir.resolve("broken.json");
        Files.writeString(malformed, "{broken", StandardCharsets.UTF_8);
        ReflexConfig fromBroken = ReflexConfig.load(malformed);
        assertEquals(ReflexMode.OFF, fromBroken.mode());
        assertEquals(ReflexOverlayMode.OFF, fromBroken.overlay());
        assertFalse(fromBroken.flash());
        assertFalse(fromBroken.pcl());
        assertEquals("{broken", Files.readString(malformed, StandardCharsets.UTF_8));

        Path wrongTypes = tempDir.resolve("wrong-types.json");
        Files.writeString(wrongTypes, """
                {"mode": 123, "chart": "yes", "flash": true, "pcl": []}
                """, StandardCharsets.UTF_8);
        ReflexConfig fromWrongTypes = ReflexConfig.load(wrongTypes);
        assertEquals(ReflexMode.OFF, fromWrongTypes.mode());
        assertEquals(ReflexOverlayMode.OFF, fromWrongTypes.overlay());
        assertTrue(fromWrongTypes.flash());
        assertFalse(fromWrongTypes.pcl());

        Path nonObject = tempDir.resolve("array.json");
        Files.writeString(nonObject, "[]", StandardCharsets.UTF_8);
        ReflexConfig fromArray = ReflexConfig.load(nonObject);
        assertEquals(ReflexMode.OFF, fromArray.mode());
        assertEquals(ReflexOverlayMode.OFF, fromArray.overlay());

        for (String invalid : new String[]{"true", "null", "{}", "\"invalid\""}) {
            Files.writeString(wrongTypes, "{\"overlay\":" + invalid + ",\"chart\":true}");
            assertEquals(ReflexOverlayMode.OFF, ReflexConfig.load(wrongTypes).overlay());
        }
    }
}
