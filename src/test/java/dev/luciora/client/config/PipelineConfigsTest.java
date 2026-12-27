package dev.luciora.client.config;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.google.gson.JsonSyntaxException;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;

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
}
