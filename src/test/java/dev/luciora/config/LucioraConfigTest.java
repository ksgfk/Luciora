package dev.luciora.config;

import com.google.gson.JsonParser;
import dev.luciora.bridge.GraphicsBackend;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

class LucioraConfigTest {
    @TempDir Path dir;

    @Test
    void firstLaunchDefaultsToD3d12OnWindowsAndVanillaElsewhere() throws IOException {
        var winDir = dir.resolve("win-config");
        var config = LucioraConfig.load(winDir, null, true);
        assertFalse(config.isRestartRequired());
        assertFalse(config.graphics().overridden());
        assertTrue(config.graphics().isLucioraActive());
        assertEquals(BackendOption.D3D12, config.graphics().active());
        assertEquals(GraphicsBackend.D3D12, config.graphics().requireRuntime());
        try (var files = Files.list(winDir)) {
            assertEquals(List.of(winDir.resolve("luciora.json")), files.toList());
        }
        assertEquals(JsonParser.parseString("""
                {"version":1,"graphics":{"backend":"D3D12"},
                 "reflex":{"mode":"ON","overlay":"OFF","flash":false,"pcl":false}}
                """), JsonParser.parseString(Files.readString(winDir.resolve("luciora.json"))));

        var otherDir = dir.resolve("other-config");
        var nonWindows = LucioraConfig.load(otherDir, null, false);
        assertFalse(nonWindows.graphics().isLucioraActive());
        assertEquals(BackendOption.VANILLA, nonWindows.graphics().active());
        assertThrows(IllegalStateException.class, nonWindows.graphics()::requireRuntime);
        assertEquals(JsonParser.parseString("""
                {"version":1,"graphics":{"backend":"VANILLA"},
                 "reflex":{"mode":"ON","overlay":"OFF","flash":false,"pcl":false}}
                """), JsonParser.parseString(Files.readString(otherDir.resolve("luciora.json"))));
    }

    @Test
    void updatesToEitherSectionPreserveTheOtherIncludingVanilla() {
        var config = LucioraConfig.load(dir, null, true);
        config.reflex().setMode(ReflexMode.ON_BOOST);
        config.reflex().setOverlay(LatencyOverlayMode.CHART);
        config.reflex().setFlash(true);
        config.reflex().setPcl(true);
        config.save();
        config.graphics().select(BackendOption.VULKAN);
        config.save();
        assertEquals(BackendOption.D3D12, config.graphics().active());
        assertFalse(config.reflex().startupPcl());
        assertTrue(config.isRestartRequired());

        var restarted = LucioraConfig.load(dir, null, true);
        assertFalse(restarted.isRestartRequired());
        assertEquals(BackendOption.VULKAN, restarted.graphics().active());
        assertEquals(ReflexMode.ON_BOOST, restarted.reflex().mode());
        assertEquals(LatencyOverlayMode.CHART, restarted.reflex().overlay());
        assertTrue(restarted.reflex().flash());
        assertTrue(restarted.reflex().startupPcl());
        restarted.graphics().select(BackendOption.VANILLA);
        restarted.save();

        var vanilla = LucioraConfig.load(dir, null, true);
        assertFalse(vanilla.graphics().isLucioraActive());
        assertEquals(BackendOption.VANILLA, vanilla.graphics().active());
        assertFalse(vanilla.isRestartRequired());
        vanilla.reflex().setPcl(false);
        assertFalse(vanilla.isRestartRequired());
        vanilla.graphics().select(BackendOption.D3D12);
        assertTrue(vanilla.isRestartRequired());
    }

    @Test
    void restartWarningClearsOnlyAfterBothChangesAreReverted() {
        var config = new LucioraConfig();
        config.reflex().setMode(ReflexMode.ON);
        config.reflex().setOverlay(LatencyOverlayMode.STATS);
        config.reflex().setFlash(true);
        assertFalse(config.isRestartRequired());
        config.graphics().select(BackendOption.VULKAN);
        assertTrue(config.isRestartRequired());
        config.reflex().setPcl(true);
        config.graphics().select(BackendOption.D3D12);
        assertTrue(config.isRestartRequired());
        config.reflex().setPcl(false);
        assertFalse(config.isRestartRequired());
    }

    @Test
    void firstLaunchOverrideDoesNotBecomeTheDefault() {
        var config = LucioraConfig.load(dir, "vulkan", true);
        assertTrue(config.graphics().overridden());
        assertEquals(BackendOption.VULKAN, config.graphics().active());
        assertEquals(BackendOption.VULKAN, config.graphics().selected());
        assertFalse(config.isRestartRequired());
        assertThrows(IllegalStateException.class, () -> config.graphics().select(BackendOption.D3D12));
        assertEquals(BackendOption.D3D12, LucioraConfig.load(dir, null, true).graphics().active());

        var forcedVanilla = LucioraConfig.load(dir, "vanilla", true);
        assertTrue(forcedVanilla.graphics().overridden());
        assertFalse(forcedVanilla.graphics().isLucioraActive());
        assertEquals(BackendOption.VANILLA, forcedVanilla.graphics().active());
        assertThrows(IllegalArgumentException.class, () -> LucioraConfig.load(dir, "d3d11", true));
    }

    @Test
    void resolveOverrideHonorsPropertyAndVanillaGraphicsBackendFlag() {
        assertNull(LucioraConfig.resolveOverride(null, "--gameDir", "run"));
        assertNull(LucioraConfig.resolveOverride("  ", "--", "--graphicsBackend", "opengl"));
        assertEquals("VANILLA", LucioraConfig.resolveOverride(null, "--graphicsBackend", "opengl"));
        assertEquals("VANILLA", LucioraConfig.resolveOverride("", "--graphicsBackend=vulkan"));
        assertEquals("VANILLA", LucioraConfig.resolveOverride(null, "-graphicsBackend", "default"));
        assertEquals("D3D12", LucioraConfig.resolveOverride("D3D12", "--graphicsBackend", "opengl"));
    }

    @Test
    void savingReflexUnderAnOverrideKeepsTheSavedBackend() throws IOException {
        Files.writeString(dir.resolve("luciora.json"), """
                {"graphics":{"backend":"vanilla"},"reflex":{"mode":"on_boost","overlay":"stats"}}
                """);
        var config = LucioraConfig.load(dir, "Vulkan", true);
        assertEquals(BackendOption.VULKAN, config.graphics().active());
        assertEquals(ReflexMode.ON_BOOST, config.reflex().mode());
        assertEquals(LatencyOverlayMode.STATS, config.reflex().overlay());
        config.reflex().setPcl(true);
        assertTrue(config.isRestartRequired());
        config.save();
        var restarted = LucioraConfig.load(dir, null, true);
        assertEquals(BackendOption.VANILLA, restarted.graphics().active());
        assertTrue(restarted.reflex().startupPcl());
        assertFalse(restarted.isRestartRequired());
    }

    @Test
    void invalidFieldsFallBackIndependently() throws IOException {
        Files.writeString(dir.resolve("luciora.json"), """
                {"graphics":{"backend":"unknown"},
                 "reflex":{"mode":12,"overlay":"chart","flash":"true","pcl":true}}
                """);
        var config = LucioraConfig.load(dir, null, true);
        assertEquals(BackendOption.D3D12, config.graphics().active());
        assertEquals(ReflexMode.ON, config.reflex().mode());
        assertEquals(LatencyOverlayMode.CHART, config.reflex().overlay());
        assertFalse(config.reflex().flash());
        assertTrue(config.reflex().pcl());
    }

    @Test
    void missingOrMalformedSectionsDoNotDiscardValidSettings() throws IOException {
        for (String json : List.of("{\"graphics\":{\"backend\":\"VULKAN\"}}",
                "{\"graphics\":{\"backend\":\"VULKAN\"},\"reflex\":[]}")) {
            Files.writeString(dir.resolve("luciora.json"), json);
            var config = LucioraConfig.load(dir, null, true);
            assertEquals(BackendOption.VULKAN, config.graphics().active());
            assertEquals(ReflexMode.ON, config.reflex().mode());
            config.reflex().setFlash(true);
            config.save();
            assertTrue(LucioraConfig.load(dir, null, true).reflex().flash());
        }
    }

    @Test
    void malformedFilesAreProtectedFromLaterSaves() throws IOException {
        Path file = dir.resolve("luciora.json");
        for (String json : List.of("{broken", "[]", "null")) {
            Files.writeString(file, json);
            var config = LucioraConfig.load(dir, "VULKAN", true);
            assertEquals(BackendOption.VULKAN, config.graphics().active());
            assertEquals(LatencyOverlayMode.OFF, config.reflex().overlay());
            config.reflex().setMode(ReflexMode.ON);
            config.save();
            assertEquals(json, Files.readString(file));
        }
    }

    @Test
    void savesRetainUnrelatedKeys() throws IOException {
        Path file = dir.resolve("luciora.json");
        Files.writeString(file, """
                {"extra":true,"graphics":{"quality":2},"reflex":{"label":"娴嬭瘯"}}
                """);
        var config = LucioraConfig.load(dir, null, true);
        config.reflex().setFlash(true);
        config.save();
        var json = JsonParser.parseString(Files.readString(file)).getAsJsonObject();
        assertTrue(json.get("extra").getAsBoolean());
        assertEquals(2, json.getAsJsonObject("graphics").get("quality").getAsInt());
        assertEquals("娴嬭瘯", json.getAsJsonObject("reflex").get("label").getAsString());
    }

    @Test
    void inMemorySettingsRejectNullChoices() {
        var config = new LucioraConfig();
        assertThrows(NullPointerException.class, () -> config.graphics().select(null));
        assertThrows(NullPointerException.class, () -> config.reflex().setMode(null));
        assertThrows(NullPointerException.class, () -> config.reflex().setOverlay(null));
        config.save();
    }
}
