package dev.luciora.client.config;

import com.google.gson.Gson;
import com.google.gson.GsonBuilder;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import com.google.gson.stream.JsonReader;
import com.google.gson.stream.JsonToken;
import com.google.gson.stream.MalformedJsonException;
import dev.luciora.bridge.NativeEnvironment;
import dev.luciora.bridge.NativeRenderer;
import java.io.EOFException;
import java.io.IOException;
import java.io.StringReader;
import java.nio.charset.StandardCharsets;
import java.nio.file.AtomicMoveNotSupportedException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.HashSet;
import java.util.Locale;
import java.util.Objects;
import java.util.function.Function;

/** Immutable client configuration loaded from <gameDir>/config/luciora.json with in-memory -Dluciora.* overrides. */
public record LucioraConfig(
    boolean rhiValidation, boolean singleThread,
    NativeRenderer.SubmissionMode terrainSubmission, String renderPipeline, PresentationLatency presentationLatency, int backBufferCount) {
    public static final LucioraConfig DEFAULT = new LucioraConfig(
        false, false,
        NativeRenderer.SubmissionMode.AUTO, "luciora:vanilla", PresentationLatency.AUTO, 0);

    public enum PresentationLatency {
        AUTO(0),
        LOW(NativeRenderer.SurfaceState.LOW_LATENCY),
        OFF(NativeRenderer.SurfaceState.DISABLE_PACING),
        REFLEX(NativeRenderer.SurfaceState.REFLEX),
        REFLEX_BOOST(NativeRenderer.SurfaceState.REFLEX_BOOST);

        public final int surfaceFlags;
        PresentationLatency(int surfaceFlags) {
            this.surfaceFlags = surfaceFlags;
        }
        public String id() {
            return name().toLowerCase(Locale.ROOT);
        }
        public boolean usesReflex() {
            return this == REFLEX || this == REFLEX_BOOST;
        }
        public PresentationLatency forDevice(boolean reflex) {
            return switch (this) {
                case LOW -> reflex ? REFLEX : LOW;
                case REFLEX, REFLEX_BOOST -> reflex ? this : LOW;
                default -> this;
            };
        }
        public static PresentationLatency parse(String value) {
            return switch (value) {
                case "auto" -> AUTO;
                case "low" -> LOW;
                case "off" -> OFF;
                case "reflex" -> REFLEX;
                case "reflex_boost" -> REFLEX_BOOST;
                default -> throw new IllegalArgumentException("Invalid presentationLatency '" + value + "' (auto, low, off, reflex, reflex_boost)");
            };
        }
    }

    public static final String PROPERTY_SINGLE_THREAD = "luciora.render.singleThread";
    public static final String PROPERTY_VALIDATION = "luciora.rhi.validation";
    public static final String PROPERTY_TERRAIN_SUBMISSION = "luciora.terrain.submission";
    public static final String PROPERTY_RENDER_PIPELINE = "luciora.render.pipeline";

    public static final String PROPERTY_PRESENTATION_LATENCY = "luciora.presentation.latency";
    public static final String PROPERTY_BACK_BUFFER_COUNT = "luciora.presentation.backBufferCount";

    private static final Gson PRETTY_GSON = new GsonBuilder().setPrettyPrinting().create();

    public LucioraConfig {
        Objects.requireNonNull(presentationLatency, "presentationLatency");
        if (backBufferCount != 0 && backBufferCount != 2 && backBufferCount != 3)
            throw new IllegalArgumentException("backBufferCount must be auto, 2 or 3");
        Objects.requireNonNull(terrainSubmission, "terrainSubmission");
        renderPipeline = parseRenderPipeline(renderPipeline);
    }

    private static String parseRenderPipeline(String id) {
        if (!id.matches("[a-z0-9_.-]+:[a-z0-9/_.-]+"))
            throw new IllegalArgumentException("Invalid render pipeline " + id);
        return "luciora:modern".equals(id) ? "luciora:urp" : id;
    }

    public static Path configPath(Path gameDirectory) {
        return Objects.requireNonNull(gameDirectory, "gameDirectory").resolve("config").resolve("luciora.json");
    }

    public static LucioraConfig load(Path gameDirectory) throws IOException {
        return load(gameDirectory, System::getProperty);
    }

    public static LucioraConfig load(Path gameDirectory, Function<String, String> properties) throws IOException {
        Objects.requireNonNull(properties, "properties");
        Path path = configPath(gameDirectory);
        if (Files.notExists(path))
            writeDefault(path);
        var parsed = parseFile(Files.readString(path, StandardCharsets.UTF_8), path);
        boolean rhiValidation = parsed.rhiValidation();
        boolean singleThread = parsed.singleThread();
        var terrainSubmission = parsed.terrainSubmission();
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
        String latencyOverride = properties.apply(PROPERTY_PRESENTATION_LATENCY);
        String buffersOverride = properties.apply(PROPERTY_BACK_BUFFER_COUNT);
        return new LucioraConfig(rhiValidation, singleThread, terrainSubmission, pipelineOverride == null ? parsed.renderPipeline() : pipelineOverride,
                                 latencyOverride == null ? parsed.presentationLatency() : PresentationLatency.parse(latencyOverride),
                                 buffersOverride == null ? parsed.backBufferCount() : parseBuffers(buffersOverride));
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
        root.addProperty("presentationLatency", DEFAULT.presentationLatency().id());
        root.addProperty("backBufferCount", "auto");
        Files.writeString(path, PRETTY_GSON.toJson(root) + "\n", StandardCharsets.UTF_8);
    }

    private static LucioraConfig parseFile(String content, Path path) {
        boolean rhiValidation = DEFAULT.rhiValidation();
        boolean singleThread = DEFAULT.singleThread();
        NativeRenderer.SubmissionMode terrainSubmission = DEFAULT.terrainSubmission();
        String renderPipeline = DEFAULT.renderPipeline();
        var latency = DEFAULT.presentationLatency();
        int buffers = DEFAULT.backBufferCount();
        var seen = new HashSet<String>();
        try (var reader = new JsonReader(new StringReader(content))) {
            if (reader.peek() != JsonToken.BEGIN_OBJECT) {
                throw new IllegalArgumentException("Luciora config must be a JSON object: " + path);
            }
            reader.beginObject();
            while (reader.hasNext()) {
                String name = reader.nextName();
                if (!seen.add(name)) {
                    throw new IllegalArgumentException("Duplicate field in luciora.json: '" + name + "'");
                }
                switch (name) {
                    case "backend" -> {
                        if (reader.peek() != JsonToken.STRING) {
                            throw new IllegalArgumentException("Field 'backend' in luciora.json must be a string");
                        }
                        // Accept the legacy field in existing configs. Minecraft owns the selection.
                        NativeEnvironment.Backend.fromProperty(reader.nextString());
                    }
                    case "rhiValidation" -> {
                        if (reader.peek() != JsonToken.BOOLEAN) {
                            throw new IllegalArgumentException("Field 'rhiValidation' in luciora.json must be a boolean");
                        }
                        rhiValidation = reader.nextBoolean();
                    }
                    case "singleThread" -> {
                        if (reader.peek() != JsonToken.BOOLEAN)
                            throw new IllegalArgumentException("Field 'singleThread' in luciora.json must be a boolean");
                        singleThread = reader.nextBoolean();
                    }
                    case "terrainSubmission" -> {
                        if (reader.peek() != JsonToken.STRING) {
                            throw new IllegalArgumentException("Field 'terrainSubmission' in luciora.json must be a string");
                        }
                        terrainSubmission = NativeRenderer.SubmissionMode.fromProperty(reader.nextString());
                    }
                    case "presentationLatency" -> {
                        if (reader.peek() != JsonToken.STRING)
                            throw new IllegalArgumentException("presentationLatency must be a string");
                        latency = PresentationLatency.parse(reader.nextString());
                    }
                    case "backBufferCount" -> {
                        var type = reader.peek();
                        if (type != JsonToken.NUMBER && type != JsonToken.STRING)
                            throw new IllegalArgumentException("backBufferCount must be auto, 2 or 3");
                        String value = reader.nextString();
                        if (type == JsonToken.STRING && !"auto".equals(value))
                            throw new IllegalArgumentException("A manual backBufferCount must be an integer");
                        buffers = parseBuffers(value);
                    }
                    case "renderPipeline" -> {
                        if (reader.peek() != JsonToken.STRING)
                            throw new IllegalArgumentException("Field 'renderPipeline' must be a string");
                        renderPipeline = reader.nextString();
                    }
                    default -> throw new IllegalArgumentException("Unknown field in luciora.json: '" + name + "'");
                }
            }
            reader.endObject();
            if (reader.peek() != JsonToken.END_DOCUMENT) {
                throw new IllegalArgumentException("Unexpected trailing tokens in luciora.json: " + path);
            }
        } catch (MalformedJsonException | EOFException | IllegalStateException failure) {
            throw new IllegalArgumentException("Malformed Luciora config JSON: " + path, failure);
        } catch (IOException failure) {
            throw new IllegalStateException("Failed to read Luciora config string: " + path, failure);
        }
        return new LucioraConfig(rhiValidation, singleThread, terrainSubmission, renderPipeline, latency, buffers);
    }

    private static int parseBuffers(String value) {
        return switch (value) {
            case "auto" -> 0;
            case "2" -> 2;
            case "3" -> 3;
            default -> throw new IllegalArgumentException("Invalid backBufferCount '" + value + "' (auto, 2, 3)");
        };
    }

    public static void savePresentationLatency(Path gameDirectory, PresentationLatency latency) throws IOException {
        saveStringSetting(gameDirectory, "presentationLatency", latency.id());
    }

    public static String saveRenderPipeline(Path gameDirectory, String pipeline) throws IOException {
        String id = parseRenderPipeline(pipeline);
        saveStringSetting(gameDirectory, "renderPipeline", id);
        return id;
    }

    private static synchronized void saveStringSetting(Path gameDirectory, String name, String value) throws IOException {
        Path path = configPath(gameDirectory);
        if (Files.notExists(path))
            writeDefault(path);
        String content = Files.readString(path, StandardCharsets.UTF_8);
        parseFile(content, path);
        var root = JsonParser.parseString(content).getAsJsonObject();
        root.addProperty(name, value);
        Path tmp = Files.createTempFile(path.getParent(), "luciora", ".tmp");
        try {
            Files.writeString(tmp, PRETTY_GSON.toJson(root) + "\n", StandardCharsets.UTF_8);
            try {
                Files.move(tmp, path, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            } catch (AtomicMoveNotSupportedException unsupported) {
                Files.move(tmp, path, StandardCopyOption.REPLACE_EXISTING);
            }
        } finally {
            Files.deleteIfExists(tmp);
        }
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

    public LucioraConfig(boolean rhiValidation, boolean singleThread, NativeRenderer.SubmissionMode terrainSubmission, String renderPipeline) {
        this(rhiValidation, singleThread, terrainSubmission, renderPipeline, PresentationLatency.AUTO, 0);
    }
}
