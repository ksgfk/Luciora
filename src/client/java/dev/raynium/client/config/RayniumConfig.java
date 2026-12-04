package dev.raynium.client.config;

import com.google.gson.Gson;
import com.google.gson.GsonBuilder;
import com.google.gson.JsonObject;
import com.google.gson.stream.JsonReader;
import com.google.gson.stream.JsonToken;
import com.google.gson.stream.MalformedJsonException;
import dev.raynium.bridge.NativeEnvironment;
import dev.raynium.bridge.NativeRenderer;
import java.io.EOFException;
import java.io.IOException;
import java.io.StringReader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashSet;
import java.util.Objects;
import java.util.function.Function;

/** Immutable client configuration loaded from <gameDir>/config/raynium.json with in-memory -Draynium.* overrides. */
public record RayniumConfig(
    boolean rhiValidation, boolean singleThread,
    NativeRenderer.SubmissionMode terrainSubmission, String renderPipeline) {
    public static final RayniumConfig DEFAULT = new RayniumConfig(
        false, false,
        NativeRenderer.SubmissionMode.AUTO, "raynium:vanilla");

    public static final String PROPERTY_SINGLE_THREAD = "raynium.render.singleThread";
    public static final String PROPERTY_VALIDATION = "raynium.rhi.validation";
    public static final String PROPERTY_TERRAIN_SUBMISSION = "raynium.terrain.submission";
    public static final String PROPERTY_RENDER_PIPELINE = "raynium.render.pipeline";

    private static final Gson PRETTY_GSON = new GsonBuilder().setPrettyPrinting().create();

    public RayniumConfig {
        Objects.requireNonNull(terrainSubmission, "terrainSubmission");
        if (!renderPipeline.matches("[a-z0-9_.-]+:[a-z0-9/_.-]+"))
            throw new IllegalArgumentException("Invalid render pipeline " + renderPipeline);
    }

    public static Path configPath(Path gameDirectory) {
        return Objects.requireNonNull(gameDirectory, "gameDirectory").resolve("config").resolve("raynium.json");
    }

    public static RayniumConfig load(Path gameDirectory) throws IOException {
        return load(gameDirectory, System::getProperty);
    }

    public static RayniumConfig load(Path gameDirectory, Function<String, String> properties) throws IOException {
        Objects.requireNonNull(properties, "properties");
        Path path = configPath(gameDirectory);
        boolean rhiValidation = DEFAULT.rhiValidation();
        boolean singleThread = DEFAULT.singleThread();
        NativeRenderer.SubmissionMode terrainSubmission = DEFAULT.terrainSubmission();
        String renderPipeline = DEFAULT.renderPipeline();

        if (Files.notExists(path)) {
            writeDefault(path);
        } else {
            String content = Files.readString(path, StandardCharsets.UTF_8);
            var parsed = parseFile(content, path);
            rhiValidation = parsed.rhiValidation();
            singleThread = parsed.singleThread();
            terrainSubmission = parsed.terrainSubmission();
            renderPipeline = parsed.renderPipeline();
        }

        String validationOverride = properties.apply(PROPERTY_VALIDATION);
        if (validationOverride != null) {
            rhiValidation = parseStrictBoolean(validationOverride, PROPERTY_VALIDATION);
        }
        String threadOverride = properties.apply(PROPERTY_SINGLE_THREAD);
        if (threadOverride != null)
            singleThread = parseStrictBoolean(threadOverride, PROPERTY_SINGLE_THREAD);
        String submissionOverride = properties.apply(PROPERTY_TERRAIN_SUBMISSION);
        if (submissionOverride != null) {
            terrainSubmission = NativeRenderer.SubmissionMode.fromProperty(submissionOverride);
        }
        String pipelineOverride = properties.apply(PROPERTY_RENDER_PIPELINE);
        return new RayniumConfig(rhiValidation, singleThread, terrainSubmission, pipelineOverride == null ? renderPipeline : pipelineOverride);
    }

    private static void writeDefault(Path path) throws IOException {
        Path parent = path.getParent();
        if (parent != null) {
            Files.createDirectories(parent);
        }
        var root = new JsonObject();
        root.addProperty("singleThread", DEFAULT.singleThread());
        root.addProperty("rhiValidation", DEFAULT.rhiValidation());
        root.addProperty("terrainSubmission", DEFAULT.terrainSubmission().propertyValue());
        root.addProperty("renderPipeline", DEFAULT.renderPipeline());
        Files.writeString(path, PRETTY_GSON.toJson(root) + "\n", StandardCharsets.UTF_8);
    }

    private static RayniumConfig parseFile(String content, Path path) {
        boolean rhiValidation = DEFAULT.rhiValidation();
        boolean singleThread = DEFAULT.singleThread();
        NativeRenderer.SubmissionMode terrainSubmission = DEFAULT.terrainSubmission();
        String renderPipeline = DEFAULT.renderPipeline();
        var seen = new HashSet<String>(4);
        try (var reader = new JsonReader(new StringReader(content))) {
            if (reader.peek() != JsonToken.BEGIN_OBJECT) {
                throw new IllegalArgumentException("Raynium config must be a JSON object: " + path);
            }
            reader.beginObject();
            while (reader.hasNext()) {
                String name = reader.nextName();
                if (!seen.add(name)) {
                    throw new IllegalArgumentException("Duplicate field in raynium.json: '" + name + "'");
                }
                switch (name) {
                    case "backend" -> {
                        if (reader.peek() != JsonToken.STRING) {
                            throw new IllegalArgumentException("Field 'backend' in raynium.json must be a string");
                        }
                        // Accept the legacy field in existing configs. Minecraft owns the selection.
                        NativeEnvironment.Backend.fromProperty(reader.nextString());
                    }
                    case "rhiValidation" -> {
                        if (reader.peek() != JsonToken.BOOLEAN) {
                            throw new IllegalArgumentException("Field 'rhiValidation' in raynium.json must be a boolean");
                        }
                        rhiValidation = reader.nextBoolean();
                    }
                    case "singleThread" -> {
                        if (reader.peek() != JsonToken.BOOLEAN)
                            throw new IllegalArgumentException("Field 'singleThread' in raynium.json must be a boolean");
                        singleThread = reader.nextBoolean();
                    }
                    case "terrainSubmission" -> {
                        if (reader.peek() != JsonToken.STRING) {
                            throw new IllegalArgumentException("Field 'terrainSubmission' in raynium.json must be a string");
                        }
                        terrainSubmission = NativeRenderer.SubmissionMode.fromProperty(reader.nextString());
                    }
                    case "renderPipeline" -> {
                        if (reader.peek() != JsonToken.STRING)
                            throw new IllegalArgumentException("Field 'renderPipeline' must be a string");
                        renderPipeline = reader.nextString();
                    }
                    default -> throw new IllegalArgumentException("Unknown field in raynium.json: '" + name + "'");
                }
            }
            reader.endObject();
            if (reader.peek() != JsonToken.END_DOCUMENT) {
                throw new IllegalArgumentException("Unexpected trailing tokens in raynium.json: " + path);
            }
        } catch (MalformedJsonException | EOFException | IllegalStateException failure) {
            throw new IllegalArgumentException("Malformed Raynium config JSON: " + path, failure);
        } catch (IOException failure) {
            throw new IllegalStateException("Failed to read Raynium config string: " + path, failure);
        }
        return new RayniumConfig(rhiValidation, singleThread, terrainSubmission, renderPipeline);
    }

    private static boolean parseStrictBoolean(String value, String propertyName) {
        if ("true".equals(value)) {
            return true;
        }
        if ("false".equals(value)) {
            return false;
        }
        throw new IllegalArgumentException("Invalid " + propertyName + "='" + value + "'; expected true or false");
    }
}
