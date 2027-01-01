package dev.luciora.client.config;

import com.google.gson.JsonParser;
import dev.luciora.bridge.GraphicsBackend;
import dev.luciora.client.config.LucioraConfig.ReflexOverlayMode;
import dev.luciora.client.reflex.ReflexMode;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

class LucioraConfigTest {
    @TempDir Path dir;

    @Test
    void firstLaunchCreatesOneFileWithBothSections() throws IOException {
        var nested = dir.resolve("config");
        var config = LucioraConfig.load(nested, null);
        assertFalse(config.isRestartRequired());
        assertFalse(config.graphics().overridden());
        assertEquals(GraphicsBackend.VULKAN, config.graphics().active());
        try (var files = Files.list(nested)) {
            assertEquals(List.of(nested.resolve("luciora.json")), files.toList());
        }
        assertEquals(JsonParser.parseString("""
                {"version":1,"graphics":{"backend":"VULKAN"},
                 "reflex":{"mode":"ON","overlay":"OFF","flash":false,"pcl":false}}
                """), JsonParser.parseString(Files.readString(nested.resolve("luciora.json"))));
    }

    @Test
    void updatesToEitherSectionPreserveTheOther() {
        var config = LucioraConfig.load(dir, null);
        config.reflex().setMode(ReflexMode.ON_BOOST);
        config.reflex().setOverlay(ReflexOverlayMode.CHART);
        config.reflex().setFlash(true);
        config.reflex().setPcl(true);
        config.save();
        config.graphics().select(GraphicsBackend.D3D12);
        config.save();
        assertEquals(GraphicsBackend.VULKAN, config.graphics().active());
        assertFalse(config.reflex().startupPcl());
        assertTrue(config.isRestartRequired());

        var restarted = LucioraConfig.load(dir, null);
        assertFalse(restarted.isRestartRequired());
        assertEquals(GraphicsBackend.D3D12, restarted.graphics().active());
        assertEquals(ReflexMode.ON_BOOST, restarted.reflex().mode());
        assertEquals(ReflexOverlayMode.CHART, restarted.reflex().overlay());
        assertTrue(restarted.reflex().flash());
        assertTrue(restarted.reflex().startupPcl());
        restarted.reflex().setOverlay(ReflexOverlayMode.STATS);
        restarted.save();
        assertEquals(GraphicsBackend.D3D12, LucioraConfig.load(dir, null).graphics().active());
    }

    @Test
    void restartWarningClearsOnlyAfterBothChangesAreReverted() {
        var config = new LucioraConfig();
        config.reflex().setMode(ReflexMode.ON);
        config.reflex().setOverlay(ReflexOverlayMode.STATS);
        config.reflex().setFlash(true);
        assertFalse(config.isRestartRequired());
        config.graphics().select(GraphicsBackend.D3D12);
        assertTrue(config.isRestartRequired());
        config.reflex().setPcl(true);
        config.graphics().select(GraphicsBackend.VULKAN);
        assertTrue(config.isRestartRequired());
        config.reflex().setPcl(false);
        assertFalse(config.isRestartRequired());
    }

    @Test
    void firstLaunchOverrideDoesNotBecomeTheDefault() {
        var config = LucioraConfig.load(dir, "d3d12");
        assertTrue(config.graphics().overridden());
        assertEquals(GraphicsBackend.D3D12, config.graphics().active());
        assertEquals(GraphicsBackend.D3D12, config.graphics().selected());
        assertFalse(config.isRestartRequired());
        assertThrows(IllegalStateException.class, () -> config.graphics().select(GraphicsBackend.VULKAN));
        assertEquals(GraphicsBackend.VULKAN, LucioraConfig.load(dir, null).graphics().active());
        assertThrows(IllegalArgumentException.class, () -> LucioraConfig.load(dir, "d3d11"));
    }

    @Test
    void savingReflexUnderAnOverrideKeepsTheSavedBackend() throws IOException {
        Files.writeString(dir.resolve("luciora.json"), """
                {"graphics":{"backend":"d3d12"},"reflex":{"mode":"on_boost","overlay":"stats"}}
                """);
        var config = LucioraConfig.load(dir, "Vulkan");
        assertEquals(GraphicsBackend.VULKAN, config.graphics().active());
        assertEquals(ReflexMode.ON_BOOST, config.reflex().mode());
        assertEquals(ReflexOverlayMode.STATS, config.reflex().overlay());
        config.reflex().setPcl(true);
        assertTrue(config.isRestartRequired());
        config.save();
        var restarted = LucioraConfig.load(dir, null);
        assertEquals(GraphicsBackend.D3D12, restarted.graphics().active());
        assertTrue(restarted.reflex().startupPcl());
        assertFalse(restarted.isRestartRequired());
    }

    @Test
    void invalidFieldsFallBackIndependently() throws IOException {
        Files.writeString(dir.resolve("luciora.json"), """
                {"graphics":{"backend":"unknown"},
                 "reflex":{"mode":12,"overlay":"chart","flash":"true","pcl":true}}
                """);
        var config = LucioraConfig.load(dir, null);
        assertEquals(GraphicsBackend.VULKAN, config.graphics().active());
        assertEquals(ReflexMode.ON, config.reflex().mode());
        assertEquals(ReflexOverlayMode.CHART, config.reflex().overlay());
        assertFalse(config.reflex().flash());
        assertTrue(config.reflex().pcl());
    }

    @Test
    void missingOrMalformedSectionsDoNotDiscardValidSettings() throws IOException {
        for (String json : List.of("{\"graphics\":{\"backend\":\"D3D12\"}}",
                "{\"graphics\":{\"backend\":\"D3D12\"},\"reflex\":[]}")) {
            Files.writeString(dir.resolve("luciora.json"), json);
            var config = LucioraConfig.load(dir, null);
            assertEquals(GraphicsBackend.D3D12, config.graphics().active());
            assertEquals(ReflexMode.ON, config.reflex().mode());
            config.reflex().setFlash(true);
            config.save();
            assertTrue(LucioraConfig.load(dir, null).reflex().flash());
        }
    }

    @Test
    void malformedFilesAreProtectedFromLaterSaves() throws IOException {
        Path file = dir.resolve("luciora.json");
        for (String json : List.of("{broken", "[]", "null")) {
            Files.writeString(file, json);
            var config = LucioraConfig.load(dir, "D3D12");
            assertEquals(GraphicsBackend.D3D12, config.graphics().active());
            assertEquals(ReflexOverlayMode.OFF, config.reflex().overlay());
            config.reflex().setMode(ReflexMode.ON);
            config.save();
            assertEquals(json, Files.readString(file));
        }
    }

    @Test
    void savesRetainUnrelatedKeys() throws IOException {
        Path file = dir.resolve("luciora.json");
        Files.writeString(file, """
                {"extra":true,"graphics":{"quality":2},"reflex":{"label":"测试"}}
                """);
        var config = LucioraConfig.load(dir, null);
        config.reflex().setFlash(true);
        config.save();
        var json = JsonParser.parseString(Files.readString(file)).getAsJsonObject();
        assertTrue(json.get("extra").getAsBoolean());
        assertEquals(2, json.getAsJsonObject("graphics").get("quality").getAsInt());
        assertEquals("测试", json.getAsJsonObject("reflex").get("label").getAsString());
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
