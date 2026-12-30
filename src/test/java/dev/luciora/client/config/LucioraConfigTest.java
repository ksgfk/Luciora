package dev.luciora.client.config;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.google.gson.JsonParser;
import dev.luciora.client.rhi.NativeEnvironment;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Properties;

import org.junit.jupiter.api.AfterEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

class LucioraConfigTest {
    @TempDir
    Path root;

    @AfterEach
    void resetLive() {
        LucioraConfig.resetLiveForTests();
    }

    @Test
    void overridesAndDeviceDefaults() throws IOException {
        Path path = root.resolve("luciora.json");
        var props = new Properties();
        var warnings = new ArrayList<String>();
        var defaults = LucioraConfig.load(path, props, warnings::add);
        assertEquals("mojang", defaults.backend());
        assertFalse(defaults.managedWorld());
        assertEquals("luciora:vanilla", defaults.worldPipeline());
        Files.writeString(path, """
            {"backend":"vulkan","worldPipeline":"luciora:titan","pbrFormat":"oldpbr",
             "presentationLatency":"low","singleThread":true,"rhiValidation":true,"backBufferCount":3}
            """);
        var config = LucioraConfig.load(path, props, warnings::add);
        assertEquals(new LucioraConfig("vulkan", "luciora:titan", true, "oldpbr", LucioraConfig.PresentationLatency.LOW, true, true, 3), config);
        props.setProperty("luciora.rhi", "d3d12");
        props.setProperty("luciora.world.managed", "false");
        props.setProperty("luciora.presentation.latency", "reflex_boost");
        var overridden = LucioraConfig.load(path, props, warnings::add);
        assertEquals("d3d12", overridden.backend());
        assertFalse(overridden.managedWorld());
        assertEquals(LucioraConfig.PresentationLatency.REFLEX_BOOST, overridden.presentationLatency());
        props.setProperty("luciora.world.pipeline", "acme:custom/pbr_v1");
        assertEquals("acme:custom/pbr_v1", LucioraConfig.load(path, props, warnings::add).worldPipeline());
        props.setProperty(LucioraConfig.PROPERTY_BACK_BUFFER_COUNT, "2");
        assertEquals(2, LucioraConfig.load(path, props, warnings::add).backBufferCount());
        props.setProperty(LucioraConfig.PROPERTY_BACK_BUFFER_COUNT, "auto");
        assertEquals(0, LucioraConfig.load(path, props, warnings::add).backBufferCount());
        assertTrue(warnings.isEmpty());
    }

    @Test
    void invalidFieldsFailIndependently() throws IOException {
        Path path = root.resolve("luciora.json");
        var props = new Properties();
        var warnings = new ArrayList<String>();
        Files.writeString(path, """
            {"backend":"vulkan","worldPipeline":null,"rhiValidation":"true","backBufferCount":1,"singleThread":true}
            """);
        props.setProperty("luciora.presentation.latency", "bad");
        var config = LucioraConfig.load(path, props, warnings::add);
        assertTrue(config.managedWorld());
        assertFalse(config.rhiValidation());
        assertTrue(config.singleThread());
        assertEquals(0, config.backBufferCount());
        assertEquals("luciora:vanilla", config.worldPipeline());
        assertEquals(4, warnings.size());
        props.setProperty("luciora.world.pipeline", "Not Valid");
        assertEquals("luciora:vanilla", LucioraConfig.load(path, props, warnings::add).worldPipeline());
        assertEquals(8, warnings.size());
        Files.writeString(path, "{");
        assertEquals("mojang", LucioraConfig.load(path, new Properties(), warnings::add).backend());
        assertEquals(9, warnings.size());
    }

    @Test
    void resolvesGraphicsApiPrecedenceAndPersistsSettingsAtomically() throws IOException {
        Path configPath = LucioraConfig.configPath(root);
        var props = new Properties();
        var warnings = new ArrayList<String>();

        // Minecraft options.txt selects Luciora backend when luciora.json omits backend.
        var optionsD3d12 = new GraphicsApiSelection.Selection(GraphicsApiSelection.Source.OPTIONS_LUCIORA, NativeEnvironment.Backend.D3D12);
        var fromOptions = LucioraConfig.load(configPath, props, optionsD3d12, warnings::add);
        assertEquals("d3d12", fromOptions.backend());
        assertTrue(fromOptions.managedWorld());

        // --graphicsBackend CLI Luciora selection overrides legacy luciora.json.
        Files.createDirectories(configPath.getParent());
        Files.writeString(configPath, """
            {"backend":"vulkan","rhiValidation":true,"singleThread":true,"managedWorld":false}
            """);
        var cliD3d12 = new GraphicsApiSelection.Selection(GraphicsApiSelection.Source.CLI_LUCIORA, NativeEnvironment.Backend.D3D12);
        assertEquals("d3d12", LucioraConfig.load(configPath, props, cliD3d12, warnings::add).backend());

        // Saving user settings preserves dev flags (rhiValidation, singleThread, managedWorld) and updates target fields.
        LucioraConfig.saveWorldPipeline(root, "luciora:titan");
        LucioraConfig.savePresentationLatency(root, LucioraConfig.PresentationLatency.REFLEX_BOOST);
        LucioraConfig.saveBackBufferCount(root, 2);
        LucioraConfig.savePbrFormat(root, "oldpbr");

        var reloaded = LucioraConfig.load(configPath, props, GraphicsApiSelection.Selection.UNSPECIFIED, warnings::add);
        assertEquals("vulkan", reloaded.backend());
        assertEquals("luciora:titan", reloaded.worldPipeline());
        assertEquals(LucioraConfig.PresentationLatency.REFLEX_BOOST, reloaded.presentationLatency());
        assertEquals(2, reloaded.backBufferCount());
        assertEquals("oldpbr", reloaded.pbrFormat());
        assertTrue(reloaded.rhiValidation());
        assertTrue(reloaded.singleThread());
        assertFalse(reloaded.managedWorld());

        // Clearing legacy backend removes only the "backend" field.
        LucioraConfig.clearLegacyBackend(root);
        var savedJson = JsonParser.parseString(Files.readString(configPath)).getAsJsonObject();
        assertFalse(savedJson.has("backend"));
        assertEquals("luciora:titan", savedJson.get("worldPipeline").getAsString());
        assertTrue(savedJson.get("rhiValidation").getAsBoolean());
        assertEquals("mojang", LucioraConfig.load(configPath, props, GraphicsApiSelection.Selection.OPTIONS_VANILLA, warnings::add).backend());
        assertTrue(warnings.isEmpty());
    }

    @Test
    void ignoresLegacyMaterialLutFieldGracefully() throws IOException {
        Path path = root.resolve("luciora.json");
        var props = new Properties();
        var warnings = new ArrayList<String>();
        Files.writeString(path, """
            {"backend":"vulkan","worldPipeline":"luciora:titan","materialLut":"gcd","pbrFormat":"oldpbr",
             "presentationLatency":"low","singleThread":false,"rhiValidation":false,"backBufferCount":2}
            """);
        var config = LucioraConfig.load(path, props, warnings::add);
        assertEquals(new LucioraConfig("vulkan", "luciora:titan", true, "oldpbr", LucioraConfig.PresentationLatency.LOW, false, false, 2), config);
        assertTrue(warnings.isEmpty(), () -> "Expected no warnings for legacy materialLut key, got: " + warnings);

        Files.writeString(path, """
            {"worldPipeline":"luciora:vanilla","materialLut":12345,"pbrFormat":"labpbr"}
            """);
        var configNonString = LucioraConfig.load(path, props, warnings::add);
        assertEquals("luciora:vanilla", configNonString.worldPipeline());
        assertEquals("labpbr", configNonString.pbrFormat());
        assertTrue(warnings.isEmpty());

        Path freshRoot = root.resolve("fresh");
        LucioraConfig.savePbrFormat(freshRoot, "oldpbr");
        var saved = JsonParser.parseString(Files.readString(LucioraConfig.configPath(freshRoot))).getAsJsonObject();
        assertFalse(saved.has("materialLut"));
        assertEquals("oldpbr", saved.get("pbrFormat").getAsString());

        Path legacyRoot = root.resolve("legacy");
        Path legacyPath = LucioraConfig.configPath(legacyRoot);
        Files.createDirectories(legacyPath.getParent());
        Files.writeString(legacyPath, """
            {"worldPipeline":"luciora:titan","materialLut":"gcd","pbrFormat":"labpbr"}
            """);
        LucioraConfig.savePbrFormat(legacyRoot, "oldpbr");
        var updatedLegacy = LucioraConfig.load(legacyPath, props, warnings::add);
        assertEquals("luciora:titan", updatedLegacy.worldPipeline());
        assertEquals("oldpbr", updatedLegacy.pbrFormat());
        assertTrue(warnings.isEmpty());
    }
}
