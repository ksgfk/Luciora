package dev.raynium.client.config;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import dev.raynium.bridge.NativeRenderer;
import dev.raynium.client.config.RayniumConfig.PresentationLatency;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Map;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

class RayniumConfigTest {
    @TempDir
    Path gameDir;

    @Test
    void createsDefaultConfigFileWhenMissing() throws IOException {
        RayniumConfig config = RayniumConfig.load(gameDir, key -> null);
        assertEquals(RayniumConfig.DEFAULT, config);
        assertEquals(config, new RayniumConfig(false, false, NativeRenderer.SubmissionMode.AUTO, "raynium:vanilla"));
        Path file = RayniumConfig.configPath(gameDir);
        assertTrue(Files.isRegularFile(file));
        String written = Files.readString(file, StandardCharsets.UTF_8);
        assertFalse(written.contains("\"backend\""));
        assertTrue(written.contains("\"rhiValidation\": false"));
        assertTrue(written.contains("\"terrainSubmission\": \"auto\""));
        assertTrue(written.contains("\"renderPipeline\": \"raynium:vanilla\""));
        assertTrue(written.contains("\"presentationLatency\": \"auto\""));
        assertTrue(written.contains("\"backBufferCount\": \"auto\""));
        assertEquals(config, RayniumConfig.load(gameDir, key -> null));
    }

    @Test
    void missingFieldsDefaultAndOverridesDoNotWriteBack() throws IOException {
        Path file = RayniumConfig.configPath(gameDir);
        Files.createDirectories(file.getParent());
        String original = "{\"backend\": \"vulkan\"}\n";
        Files.writeString(file, original, StandardCharsets.UTF_8);

        RayniumConfig fromFile = RayniumConfig.load(gameDir, key -> null);
        assertFalse(fromFile.rhiValidation());
        assertFalse(fromFile.singleThread());
        assertEquals(NativeRenderer.SubmissionMode.AUTO, fromFile.terrainSubmission());
        assertEquals("raynium:vanilla", fromFile.renderPipeline());

        Map<String, String> props = Map.of(
            RayniumConfig.PROPERTY_SINGLE_THREAD, "true",
            RayniumConfig.PROPERTY_VALIDATION, "true",
            RayniumConfig.PROPERTY_TERRAIN_SUBMISSION, "indirect",
            RayniumConfig.PROPERTY_RENDER_PIPELINE, "fixture:world/forward");
        RayniumConfig overridden = RayniumConfig.load(gameDir, props::get);
        assertTrue(overridden.rhiValidation());
        assertTrue(overridden.singleThread());
        assertEquals(NativeRenderer.SubmissionMode.INDIRECT, overridden.terrainSubmission());
        assertEquals("fixture:world/forward", overridden.renderPipeline());
        assertEquals(original, Files.readString(file, StandardCharsets.UTF_8));
    }

    @Test
    void failsFastOnUnknownFieldsWrongTypesInvalidEnumsAndMalformedJson() throws IOException {
        Path file = RayniumConfig.configPath(gameDir);
        Files.createDirectories(file.getParent());

        for (String invalid : new String[] {
                 "{\"unknown\": true}",
                 "{\"presentationLatency\": \"fast\"}",
                 "{\"backBufferCount\": 1}",
                 "{\"backBufferCount\": \"2\"}",
                 "{\"backend\": \"vulkn\"}",
                 "{\"backend\": 123}",
                 "{\"backend\": null}",
                 "{\"rhiValidation\": \"true\"}",
                 "{\"terrainSubmission\": \"DIRECT\"}",
                 "{\"renderPipeline\": true}",
                 "{\"renderPipeline\": \"Vanilla\"}",
                 "{\"renderPipeline\": \"fixture:world:forward\"}",
                 "{\"backend\": \"d3d12\", \"backend\": \"vulkan\"}",
                 "[]",
                 "{broken",
                 "{\"backend\": \"d3d12\"} trailing"}) {
            Files.writeString(file, invalid, StandardCharsets.UTF_8);
            assertThrows(IllegalArgumentException.class, () -> RayniumConfig.load(gameDir, key -> null), invalid);
            assertThrows(IllegalArgumentException.class,
                         () -> RayniumConfig.load(gameDir, Map.of(RayniumConfig.PROPERTY_RENDER_PIPELINE, "fixture:valid")::get), invalid);
        }
    }

    @Test
    void presentationSettingsRoundTripWithoutPersistingOverrides() throws IOException {
        var file = RayniumConfig.configPath(gameDir);
        Files.createDirectories(file.getParent());
        Files.writeString(file, "{\"singleThread\":true,\"backBufferCount\":2}");
        var config = RayniumConfig.load(gameDir, Map.of(RayniumConfig.PROPERTY_PRESENTATION_LATENCY, "low",
                                                        RayniumConfig.PROPERTY_BACK_BUFFER_COUNT, "3")::get);
        assertEquals(PresentationLatency.LOW, config.presentationLatency());
        assertEquals(3, config.backBufferCount());
        RayniumConfig.savePresentationLatency(gameDir, PresentationLatency.OFF);
        config = RayniumConfig.load(gameDir, key -> null);
        assertEquals(PresentationLatency.OFF, config.presentationLatency());
        assertEquals(2, config.backBufferCount());
        assertTrue(config.singleThread());
    }

    @Test
    void sharedPresentationPolicyAdaptsToDeviceSupport() {
        for (var mode : PresentationLatency.values())
            assertEquals(mode, PresentationLatency.parse(mode.id()));
        assertEquals(PresentationLatency.REFLEX, PresentationLatency.LOW.forDevice(true));
        assertEquals(PresentationLatency.REFLEX_BOOST, PresentationLatency.REFLEX_BOOST.forDevice(true));
        assertEquals(PresentationLatency.LOW, PresentationLatency.REFLEX.forDevice(false));
        assertEquals(PresentationLatency.LOW, PresentationLatency.REFLEX_BOOST.forDevice(false));
        for (var mode : new PresentationLatency[] {PresentationLatency.AUTO, PresentationLatency.OFF}) {
            assertEquals(mode, mode.forDevice(false));
            assertEquals(mode, mode.forDevice(true));
        }
    }

    @Test
    void singleThreadConfigCanBeOverriddenInEitherDirection() throws IOException {
        var path = RayniumConfig.configPath(gameDir);
        Files.createDirectories(path.getParent());
        Files.writeString(path, "{\"singleThread\": true}");
        assertTrue(RayniumConfig.load(gameDir, key -> null).singleThread());
        assertFalse(RayniumConfig.load(gameDir, Map.of(RayniumConfig.PROPERTY_SINGLE_THREAD, "false")::get).singleThread());
        assertThrows(IllegalArgumentException.class,
                     () -> RayniumConfig.load(gameDir, Map.of(RayniumConfig.PROPERTY_SINGLE_THREAD, "yes")::get));
        Files.writeString(path, "{\"singleThread\": \"true\"}");
        assertThrows(IllegalArgumentException.class, () -> RayniumConfig.load(gameDir, key -> null));
    }

    @Test
    void failsFastOnInvalidPropertyOverrides() throws IOException {
        assertThrows(IllegalArgumentException.class,
                     () -> RayniumConfig.load(gameDir, Map.of(RayniumConfig.PROPERTY_RENDER_PIPELINE, "unqualified")::get));
        assertThrows(IllegalArgumentException.class,
                     () -> RayniumConfig.load(gameDir, Map.of(RayniumConfig.PROPERTY_VALIDATION, "yes")::get));
        assertThrows(IllegalArgumentException.class,
                     () -> RayniumConfig.load(gameDir, Map.of(RayniumConfig.PROPERTY_TERRAIN_SUBMISSION, "fast")::get));
    }
}
