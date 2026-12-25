package dev.luciora.client.config;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Properties;

import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

class LucioraConfigTest {
    @TempDir
    Path root;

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
            {"backend":"vulkan","worldPipeline":"luciora:modern","materialLut":"gcd","pbrFormat":"oldpbr",
             "presentationLatency":"low","singleThread":true,"rhiValidation":true,"backBufferCount":3}
            """);
        var config = LucioraConfig.load(path, props, warnings::add);
        assertEquals(new LucioraConfig("vulkan", "luciora:modern", true, "gcd", "oldpbr", LucioraConfig.PresentationLatency.LOW, true, true, 3), config);
        props.setProperty("luciora.rhi", "d3d12");
        props.setProperty("luciora.world.managed", "false");
        props.setProperty("luciora.presentation.latency", "reflex_boost");
        var overridden = LucioraConfig.load(path, props, warnings::add);
        assertEquals("d3d12", overridden.backend());
        assertFalse(overridden.managedWorld());
        assertEquals(LucioraConfig.PresentationLatency.REFLEX_BOOST, overridden.presentationLatency());
        props.setProperty("luciora.world.pipeline", "acme:custom/pbr_v1");
        assertEquals("acme:custom/pbr_v1", LucioraConfig.load(path, props, warnings::add).worldPipeline());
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
}
