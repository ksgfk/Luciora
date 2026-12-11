package dev.luciora.client.config;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import dev.luciora.bridge.NativeRenderer;
import dev.luciora.client.config.LucioraConfig.PresentationLatency;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Map;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

class LucioraConfigTest {
    @TempDir
    Path gameDir;

    @Test
    void createsDefaultConfigFileWhenMissing() throws IOException {
        LucioraConfig config = LucioraConfig.load(gameDir, key -> null);
        assertEquals(LucioraConfig.DEFAULT, config);
        assertEquals(config, new LucioraConfig(false, false, NativeRenderer.SubmissionMode.AUTO, "luciora:vanilla"));
        Path file = LucioraConfig.configPath(gameDir);
        assertTrue(Files.isRegularFile(file));
        String written = Files.readString(file, StandardCharsets.UTF_8);
        assertFalse(written.contains("\"backend\""));
        assertTrue(written.contains("\"rhiValidation\": false"));
        assertTrue(written.contains("\"terrainSubmission\": \"auto\""));
        assertTrue(written.contains("\"renderPipeline\": \"luciora:vanilla\""));
        assertTrue(written.contains("\"presentationLatency\": \"auto\""));
        assertTrue(written.contains("\"backBufferCount\": \"auto\""));
        assertEquals(config, LucioraConfig.load(gameDir, key -> null));
    }

    @Test
    void hdrSettingsPreserveFileValuesAcrossPropertyOverrides() throws IOException {
        LucioraConfig.saveHdrMode(gameDir, LucioraConfig.HdrMode.HDR10);
        LucioraConfig.saveHdrLuminance(gameDir, LucioraConfig.HdrLuminance.PAPER, 420);
        var config = LucioraConfig.load(gameDir, Map.of("luciora.presentation.hdrPaperWhiteNits", "auto",
                                                        "luciora.presentation.hdrUiNits", "90")::get);
        assertEquals(new LucioraConfig.HdrSettings(LucioraConfig.HdrMode.HDR10, 0, 0, 90), config.hdr());
        assertEquals(420, LucioraConfig.load(gameDir, key -> null).hdr().paper());
        assertThrows(IllegalArgumentException.class, () -> LucioraConfig.load(gameDir, Map.of("luciora.presentation.hdrPeakNits", "399")::get));
        assertThrows(IllegalArgumentException.class, () -> LucioraConfig.load(gameDir, Map.of("luciora.presentation.hdrMode", "hdr")::get));
    }

    @Test
    void rendererSettingsSurvivePipelineSwitches() throws IOException {
        var file = LucioraConfig.configPath(gameDir);
        Files.createDirectories(file.getParent());
        Files.writeString(file, """
            {"worldRenderers":{"luciora:urp":{"renderScale":0.67,"tonemapOperator":"neutral"}}}
            """);
        LucioraConfig.saveRenderPipeline(gameDir, "luciora:urp");
        var config = LucioraConfig.load(gameDir, key -> null);
        assertEquals("{\"renderScale\":0.67,\"tonemapOperator\":\"neutral\"}", config.rendererConfig("luciora:urp"));
        assertEquals("{}", config.rendererConfig("luciora:vanilla"));
        Files.writeString(file, """
            {"worldRenderers":{"luciora:urp":{"renderScale":1,"renderScale":0.25}}}
            """);
        assertThrows(IllegalArgumentException.class, () -> LucioraConfig.load(gameDir, key -> null));
    }

    @Test
    void loadsTheRenamedUrpPipelineFromExistingConfigs() throws IOException {
        Path file = LucioraConfig.configPath(gameDir);
        Files.createDirectories(file.getParent());
        for (String id : new String[] {"luciora:modern", "luciora:urp"}) {
            Files.writeString(file, "{\"renderPipeline\":\"" + id + "\"}", StandardCharsets.UTF_8);
            assertEquals("luciora:urp", LucioraConfig.load(gameDir, key -> null).renderPipeline());
        }
    }

    @Test
    void missingFieldsDefaultAndOverridesDoNotWriteBack() throws IOException {
        Path file = LucioraConfig.configPath(gameDir);
        Files.createDirectories(file.getParent());
        String original = "{\"backend\": \"vulkan\"}\n";
        Files.writeString(file, original, StandardCharsets.UTF_8);

        LucioraConfig fromFile = LucioraConfig.load(gameDir, key -> null);
        assertFalse(fromFile.rhiValidation());
        assertFalse(fromFile.singleThread());
        assertEquals(NativeRenderer.SubmissionMode.AUTO, fromFile.terrainSubmission());
        assertEquals("luciora:vanilla", fromFile.renderPipeline());

        Map<String, String> props = Map.of(
            LucioraConfig.PROPERTY_SINGLE_THREAD, "true",
            LucioraConfig.PROPERTY_VALIDATION, "true",
            LucioraConfig.PROPERTY_TERRAIN_SUBMISSION, "indirect",
            LucioraConfig.PROPERTY_RENDER_PIPELINE, "fixture:world/forward");
        LucioraConfig overridden = LucioraConfig.load(gameDir, props::get);
        assertTrue(overridden.rhiValidation());
        assertTrue(overridden.singleThread());
        assertEquals(NativeRenderer.SubmissionMode.INDIRECT, overridden.terrainSubmission());
        assertEquals("fixture:world/forward", overridden.renderPipeline());
        assertEquals(original, Files.readString(file, StandardCharsets.UTF_8));
    }

    @Test
    void failsFastOnUnknownFieldsWrongTypesInvalidEnumsAndMalformedJson() throws IOException {
        Path file = LucioraConfig.configPath(gameDir);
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
            assertThrows(IllegalArgumentException.class, () -> LucioraConfig.load(gameDir, key -> null), invalid);
            assertThrows(IllegalArgumentException.class,
                         () -> LucioraConfig.load(gameDir, Map.of(LucioraConfig.PROPERTY_RENDER_PIPELINE, "fixture:valid")::get), invalid);
        }
    }

    @Test
    void presentationSettingsRoundTripWithoutPersistingOverrides() throws IOException {
        var file = LucioraConfig.configPath(gameDir);
        Files.createDirectories(file.getParent());
        Files.writeString(file, "{\"singleThread\":true,\"backBufferCount\":2}");
        var config = LucioraConfig.load(gameDir, Map.of(LucioraConfig.PROPERTY_PRESENTATION_LATENCY, "low",
                                                        LucioraConfig.PROPERTY_BACK_BUFFER_COUNT, "3")::get);
        assertEquals(PresentationLatency.LOW, config.presentationLatency());
        assertEquals(3, config.backBufferCount());
        LucioraConfig.savePresentationLatency(gameDir, PresentationLatency.OFF);
        config = LucioraConfig.load(gameDir, key -> null);
        assertEquals(PresentationLatency.OFF, config.presentationLatency());
        assertEquals(2, config.backBufferCount());
        assertTrue(config.singleThread());
    }

    @Test
    void savesPipelineForNextStartupAndPreservesOtherSettings() throws IOException {
        Path file = LucioraConfig.configPath(gameDir);
        Files.createDirectories(file.getParent());
        Files.writeString(file, "{\"backBufferCount\":2,\"singleThread\":true}");
        LucioraConfig.saveRenderPipeline(gameDir, "luciora:urp");
        LucioraConfig.savePresentationLatency(gameDir, PresentationLatency.LOW);
        var saved = LucioraConfig.load(gameDir, key -> null);
        assertEquals("luciora:urp", saved.renderPipeline());
        assertEquals(2, saved.backBufferCount());
        assertTrue(saved.singleThread());
        assertEquals("luciora:vanilla", LucioraConfig.load(gameDir, Map.of(LucioraConfig.PROPERTY_RENDER_PIPELINE, "luciora:vanilla")::get).renderPipeline());
        assertThrows(IllegalArgumentException.class, () -> LucioraConfig.saveRenderPipeline(gameDir, "broken"));
        assertEquals(saved, LucioraConfig.load(gameDir, key -> null));
        LucioraConfig.saveRenderPipeline(gameDir, "luciora:vanilla");
        assertEquals("luciora:vanilla", LucioraConfig.load(gameDir, key -> null).renderPipeline());
        assertEquals(PresentationLatency.LOW, LucioraConfig.load(gameDir, key -> null).presentationLatency());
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
        var path = LucioraConfig.configPath(gameDir);
        Files.createDirectories(path.getParent());
        Files.writeString(path, "{\"singleThread\": true}");
        assertTrue(LucioraConfig.load(gameDir, key -> null).singleThread());
        assertFalse(LucioraConfig.load(gameDir, Map.of(LucioraConfig.PROPERTY_SINGLE_THREAD, "false")::get).singleThread());
        assertThrows(IllegalArgumentException.class,
                     () -> LucioraConfig.load(gameDir, Map.of(LucioraConfig.PROPERTY_SINGLE_THREAD, "yes")::get));
        Files.writeString(path, "{\"singleThread\": \"true\"}");
        assertThrows(IllegalArgumentException.class, () -> LucioraConfig.load(gameDir, key -> null));
    }

    @Test
    void failsFastOnInvalidPropertyOverrides() throws IOException {
        assertThrows(IllegalArgumentException.class,
                     () -> LucioraConfig.load(gameDir, Map.of(LucioraConfig.PROPERTY_RENDER_PIPELINE, "unqualified")::get));
        assertThrows(IllegalArgumentException.class,
                     () -> LucioraConfig.load(gameDir, Map.of(LucioraConfig.PROPERTY_VALIDATION, "yes")::get));
        assertThrows(IllegalArgumentException.class,
                     () -> LucioraConfig.load(gameDir, Map.of(LucioraConfig.PROPERTY_TERRAIN_SUBMISSION, "fast")::get));
    }
}
