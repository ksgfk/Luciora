package dev.luciora.client.config;

import com.google.gson.Gson;
import com.google.gson.GsonBuilder;
import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParseException;
import com.google.gson.Strictness;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.AtomicMoveNotSupportedException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.Objects;

import org.slf4j.LoggerFactory;

/**
 * Per-pipeline JSON passthrough table read from and persisted to config/luciora-pipelines.json.
 */
public final class PipelineConfigs {
    public static final String FILE_NAME = "luciora-pipelines.json";
    private static final Gson JSON = new GsonBuilder().setStrictness(Strictness.STRICT).serializeNulls().create();
    private static final Gson PRETTY_JSON = new GsonBuilder().setStrictness(Strictness.STRICT).serializeNulls().setPrettyPrinting().create();
    private static final PipelineConfigs EMPTY = new PipelineConfigs(Map.of());

    private final Map<String, String> entries;

    private PipelineConfigs(Map<String, String> entries) {
        this.entries = entries;
    }

    public static PipelineConfigs empty() {
        return EMPTY;
    }

    public static Path configPath(Path gameDirectory) {
        return Objects.requireNonNull(gameDirectory, "gameDirectory").resolve("config").resolve(FILE_NAME);
    }

    public static PipelineConfigs loadOrEmpty(Path gameDirectory) {
        try {
            return loadStrict(gameDirectory);
        } catch (IOException | JsonParseException | IllegalArgumentException failure) {
            LoggerFactory.getLogger("luciora").warn("Cannot load config/{}: {}", FILE_NAME, failure.getMessage());
            return EMPTY;
        }
    }

    public static PipelineConfigs loadStrict(Path gameDirectory) throws IOException {
        Path path = configPath(gameDirectory);
        if (!Files.exists(path)) {
            return EMPTY;
        }
        try (var reader = Files.newBufferedReader(path, StandardCharsets.UTF_8)) {
            JsonElement parsed = JSON.fromJson(reader, JsonElement.class);
            if (parsed == null || !parsed.isJsonObject()) {
                throw new IllegalArgumentException("Expected a top-level JSON object in " + path);
            }
            return fromRoot(parsed.getAsJsonObject());
        }
    }

    /**
     * Atomically updates one pipeline's object entry in config/luciora-pipelines.json while preserving other pipelines.
     */
    public static PipelineConfigs savePipeline(Path gameDirectory, String pipelineId, String pipelineJson) throws IOException {
        if (pipelineId == null || pipelineId.isBlank()) {
            throw new IllegalArgumentException("Pipeline ID must not be blank");
        }
        JsonElement pipelineElement = JSON.fromJson(pipelineJson, JsonElement.class);
        if (pipelineElement == null || !pipelineElement.isJsonObject()) {
            throw new IllegalArgumentException("Expected a JSON object for pipeline '" + pipelineId + "'");
        }
        Path path = configPath(gameDirectory);
        JsonObject root = new JsonObject();
        if (Files.exists(path)) {
            try (var reader = Files.newBufferedReader(path, StandardCharsets.UTF_8)) {
                JsonElement existing = JSON.fromJson(reader, JsonElement.class);
                if (existing == null || !existing.isJsonObject()) {
                    throw new IllegalArgumentException("Expected a top-level JSON object in " + path);
                }
                root = existing.getAsJsonObject();
                for (var entry : root.entrySet()) {
                    if (!entry.getValue().isJsonObject()) {
                        throw new IllegalArgumentException("Expected JSON object for pipeline '" + entry.getKey() + "'");
                    }
                }
            }
        }
        root.add(pipelineId, pipelineElement.getAsJsonObject());
        Path parent = path.getParent();
        if (parent != null) {
            Files.createDirectories(parent);
        }
        Path tmp = Files.createTempFile(parent, "luciora-pipelines-", ".tmp");
        try {
            Files.writeString(tmp, PRETTY_JSON.toJson(root) + "\n", StandardCharsets.UTF_8);
            try {
                Files.move(tmp, path, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            } catch (AtomicMoveNotSupportedException unsupported) {
                Files.move(tmp, path, StandardCopyOption.REPLACE_EXISTING);
            }
        } finally {
            Files.deleteIfExists(tmp);
        }
        return fromRoot(root);
    }

    private static PipelineConfigs fromRoot(JsonObject root) {
        var map = new LinkedHashMap<String, String>();
        for (var entry : root.entrySet()) {
            if (!entry.getValue().isJsonObject()) {
                throw new IllegalArgumentException("Expected JSON object for pipeline '" + entry.getKey() + "'");
            }
            map.put(entry.getKey(), JSON.toJson(entry.getValue()));
        }
        return new PipelineConfigs(Collections.unmodifiableMap(map));
    }

    public String jsonFor(String pipelineId) {
        return entries.getOrDefault(pipelineId, "{}");
    }

    public Map<String, String> all() {
        return entries;
    }

    /**
     * Merge a JSON patch onto baseJson (an empty patch "{}" resets to "{}"). Throws on invalid JSON shapes.
     */
    public static String mergeJson(String baseJson, String patchJson) {
        JsonElement patchElement = JSON.fromJson(patchJson, JsonElement.class);
        if (patchElement == null || !patchElement.isJsonObject()) {
            throw new IllegalArgumentException("Expected a JSON object");
        }
        JsonObject patch = patchElement.getAsJsonObject();
        if (patch.isEmpty()) {
            return "{}";
        }
        JsonObject merged = new JsonObject();
        if (baseJson != null && !baseJson.isBlank()) {
            JsonElement baseElement = JSON.fromJson(baseJson, JsonElement.class);
            if (baseElement != null && baseElement.isJsonObject()) {
                for (var entry : baseElement.getAsJsonObject().entrySet()) {
                    merged.add(entry.getKey(), entry.getValue().deepCopy());
                }
            }
        }
        for (var entry : patch.entrySet()) {
            merged.add(entry.getKey(), entry.getValue().deepCopy());
        }
        return JSON.toJson(merged);
    }
}
