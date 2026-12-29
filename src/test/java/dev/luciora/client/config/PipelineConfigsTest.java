package dev.luciora.client.config;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import com.google.gson.JsonSyntaxException;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;

import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

final class PipelineConfigsTest {
    @TempDir
    Path gameDir;

    @Test
    void returnsEmptyWhenConfigFileIsMissing() throws IOException {
        var configs = PipelineConfigs.loadStrict(gameDir);
        assertTrue(configs.all().isEmpty());
        assertEquals("{}", configs.jsonFor("luciora:titan"));
    }

    @Test
    void loadsValidObjectEntriesAndDefaultsMissingIds() throws IOException {
        var configDir = Files.createDirectory(gameDir.resolve("config"));
        Files.writeString(configDir.resolve(PipelineConfigs.FILE_NAME), """
            {
              "luciora:titan": {"exposureEv": 0.5, "viewTransform": "agx"},
              "luciora:vanilla": {}
            }
            """);
        var configs = PipelineConfigs.loadStrict(gameDir);
        assertEquals(2, configs.all().size());
        assertEquals("{\"exposureEv\":0.5,\"viewTransform\":\"agx\"}", configs.jsonFor("luciora:titan"));
        assertEquals("{}", configs.jsonFor("luciora:vanilla"));
        assertEquals("{}", configs.jsonFor("luciora:unknown"));
    }

    @Test
    void rejectsMalformedJsonAndNonObjectShapes() throws IOException {
        var configDir = Files.createDirectory(gameDir.resolve("config"));
        var file = configDir.resolve(PipelineConfigs.FILE_NAME);

        Files.writeString(file, "[]");
        assertThrows(IllegalArgumentException.class, () -> PipelineConfigs.loadStrict(gameDir));
        assertTrue(PipelineConfigs.loadOrEmpty(gameDir).all().isEmpty());

        Files.writeString(file, "{\"luciora:titan\": \"bad\"}");
        assertThrows(IllegalArgumentException.class, () -> PipelineConfigs.loadStrict(gameDir));

        Files.writeString(file, "{not-json");
        assertThrows(JsonSyntaxException.class, () -> PipelineConfigs.loadStrict(gameDir));
        assertTrue(PipelineConfigs.loadOrEmpty(gameDir).all().isEmpty());
    }

    @Test
    void mergesPatchesAndResetsOnEmptyObject() {
        assertEquals("{\"a\":1,\"b\":2,\"c\":3}", PipelineConfigs.mergeJson("{\"a\":1,\"b\":0}", "{\"b\":2,\"c\":3}"));
        assertEquals("{}", PipelineConfigs.mergeJson("{\"a\":1}", "{}"));
        assertEquals("{\"x\":true}", PipelineConfigs.mergeJson("", "{\"x\":true}"));
        assertThrows(IllegalArgumentException.class, () -> PipelineConfigs.mergeJson("{}", "[]"));
        assertThrows(JsonSyntaxException.class, () -> PipelineConfigs.mergeJson("{}", "{"));
    }

    @Test
    void loadsSerializesAndPatchesAllTier2ShadowAndAoKeys() throws IOException {
        var configDir = Files.createDirectory(gameDir.resolve("config"));
        Files.writeString(configDir.resolve(PipelineConfigs.FILE_NAME), """
            {
              "luciora:titan": {
                "shadows": true,
                "vsmCascades": 3,
                "pcss": true,
                "contactShadows": false,
                "horizonShadows": true,
                "ao": "cortao",
                "aoQuality": "high",
                "aoRadius": 3.5
              }
            }
            """);

        var configs = PipelineConfigs.loadStrict(gameDir);
        String loadedJson = configs.jsonFor("luciora:titan");
        JsonObject loaded = JsonParser.parseString(loadedJson).getAsJsonObject();
        assertEquals(8, loaded.size());
        assertTrue(loaded.get("shadows").getAsBoolean());
        assertEquals(3, loaded.get("vsmCascades").getAsInt());
        assertTrue(loaded.get("pcss").getAsBoolean());
        assertFalse(loaded.get("contactShadows").getAsBoolean());
        assertTrue(loaded.get("horizonShadows").getAsBoolean());
        assertEquals("cortao", loaded.get("ao").getAsString());
        assertEquals("high", loaded.get("aoQuality").getAsString());
        assertEquals(3.5, loaded.get("aoRadius").getAsDouble(), 1e-6);

        String patchedJson = PipelineConfigs.mergeJson(loadedJson, """
            {
              "shadows": false,
              "vsmCascades": 2,
              "pcss": false,
              "contactShadows": true,
              "horizonShadows": false,
              "ao": "off",
              "aoQuality": "low",
              "aoRadius": 1.25
            }
            """);
        JsonObject patched = JsonParser.parseString(patchedJson).getAsJsonObject();
        assertEquals(8, patched.size());
        assertFalse(patched.get("shadows").getAsBoolean());
        assertEquals(2, patched.get("vsmCascades").getAsInt());
        assertFalse(patched.get("pcss").getAsBoolean());
        assertTrue(patched.get("contactShadows").getAsBoolean());
        assertFalse(patched.get("horizonShadows").getAsBoolean());
        assertEquals("off", patched.get("ao").getAsString());
        assertEquals("low", patched.get("aoQuality").getAsString());
        assertEquals(1.25, patched.get("aoRadius").getAsDouble(), 1e-6);

        String partialPatch = PipelineConfigs.mergeJson(patchedJson, "{\"shadows\":true,\"vsmCascades\":4}");
        JsonObject partial = JsonParser.parseString(partialPatch).getAsJsonObject();
        assertEquals(8, partial.size());
        assertTrue(partial.get("shadows").getAsBoolean());
        assertEquals(4, partial.get("vsmCascades").getAsInt());
        assertEquals("off", partial.get("ao").getAsString());
        assertEquals("{}", PipelineConfigs.mergeJson(partialPatch, "{}"));
    }

    @Test
    void loadsAndPatchesAllEighteenDebugViewNames() throws IOException {
        List<String> debugViews = List.of(
            "none",
            "vis_clusters",
            "tile_classification",
            "albedo",
            "world_normal",
            "geometric_normal",
            "roughness_metallic",
            "ao",
            "material_id",
            "emissive_lightmap",
            "motion_vectors",
            "sky_aerial_lut",
            "exposure_histogram",
            "direct_shadow",
            "vsm_pages",
            "height_clipmap",
            "cortao",
            "bent_normal");
        assertEquals(18, debugViews.size());

        var configDir = Files.createDirectory(gameDir.resolve("config"));
        Path configFile = configDir.resolve(PipelineConfigs.FILE_NAME);
        String current = "{\"shadows\":true,\"ao\":\"cortao\"}";
        for (String view : debugViews) {
            Files.writeString(configFile, "{\"luciora:titan\":{\"debugView\":\"" + view + "\"}}");
            var loaded = PipelineConfigs.loadStrict(gameDir);
            assertEquals("{\"debugView\":\"" + view + "\"}", loaded.jsonFor("luciora:titan"));

            current = PipelineConfigs.mergeJson(current, "{\"debugView\":\"" + view + "\"}");
            JsonObject parsed = JsonParser.parseString(current).getAsJsonObject();
            assertEquals(view, parsed.get("debugView").getAsString());
            assertTrue(parsed.get("shadows").getAsBoolean());
            assertEquals("cortao", parsed.get("ao").getAsString());
        }
    }

    @Test
    void preservesExplicitNullsInLoadAndPatchWithoutSynthesizingOmittedKeys() throws IOException {
        var configDir = Files.createDirectory(gameDir.resolve("config"));
        Path configFile = configDir.resolve(PipelineConfigs.FILE_NAME);
        Files.writeString(configFile, """
            {
              "luciora:titan": {
                "shadows": true,
                "contactShadows": null
              }
            }
            """);

        var loaded = PipelineConfigs.loadStrict(gameDir);
        assertEquals("{\"shadows\":true,\"contactShadows\":null}", loaded.jsonFor("luciora:titan"));

        Files.writeString(configFile, "{\"luciora:titan\":{\"contactShadows\":null}}");
        assertEquals("{\"contactShadows\":null}", PipelineConfigs.loadStrict(gameDir).jsonFor("luciora:titan"));

        assertEquals(
            "{\"contactShadows\":null}",
            PipelineConfigs.mergeJson("{\"contactShadows\":false}", "{\"contactShadows\":null}"));
        assertEquals(
            "{\"contactShadows\":false,\"ao\":null}",
            PipelineConfigs.mergeJson("{\"contactShadows\":false}", "{\"ao\":null}"));
        assertEquals("{}", PipelineConfigs.mergeJson("{\"contactShadows\":false}", "{}"));
    }

    @Test
    void savesPipelineAtomicallyWhilePreservingOtherPipelinesAndNulls() throws IOException {
        var first = PipelineConfigs.savePipeline(gameDir, "luciora:titan", "{\"shadows\":false,\"vsmCascades\":3}");
        assertEquals("{\"shadows\":false,\"vsmCascades\":3}", first.jsonFor("luciora:titan"));

        var second = PipelineConfigs.savePipeline(gameDir, "acme:custom", "{\"preset\":null}");
        assertEquals("{\"shadows\":false,\"vsmCascades\":3}", second.jsonFor("luciora:titan"));
        assertEquals("{\"preset\":null}", second.jsonFor("acme:custom"));

        var reset = PipelineConfigs.savePipeline(gameDir, "luciora:titan", "{}");
        assertEquals("{}", reset.jsonFor("luciora:titan"));
        assertEquals("{\"preset\":null}", reset.jsonFor("acme:custom"));

        var reloaded = PipelineConfigs.loadStrict(gameDir);
        assertEquals("{}", reloaded.jsonFor("luciora:titan"));
        assertEquals("{\"preset\":null}", reloaded.jsonFor("acme:custom"));

        assertThrows(IllegalArgumentException.class, () -> PipelineConfigs.savePipeline(gameDir, "luciora:titan", "[]"));
        assertThrows(IllegalArgumentException.class, () -> PipelineConfigs.savePipeline(gameDir, " ", "{}"));
    }
}
