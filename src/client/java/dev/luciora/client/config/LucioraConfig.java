package dev.luciora.client.config;

import com.google.gson.Gson;
import com.google.gson.GsonBuilder;
import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParseException;
import com.google.gson.Strictness;
import dev.luciora.bridge.NativeLibraryLocator;
import dev.luciora.bridge.NativeLibraryLocator.Availability;
import dev.luciora.bridge.NativePlatform;
import dev.luciora.client.rhi.NativeRenderer;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.AtomicMoveNotSupportedException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.Locale;
import java.util.Objects;
import java.util.Properties;
import java.util.Set;
import java.util.function.Consumer;
import java.util.regex.Pattern;

import net.fabricmc.loader.api.FabricLoader;
import org.slf4j.LoggerFactory;

/**
 * Immutable startup snapshot shared by Mixin admission and device creation, plus atomic config persistence.
 */
public record LucioraConfig(String backend, String worldPipeline, boolean managedWorld, String materialLut,
                            String pbrFormat, PresentationLatency presentationLatency, boolean rhiValidation,
                            boolean singleThread, int backBufferCount) {
    public static final String PROPERTY_BACKEND = "luciora.rhi";
    public static final String PROPERTY_WORLD_PIPELINE = "luciora.world.pipeline";
    public static final String PROPERTY_MANAGED_WORLD = "luciora.world.managed";
    public static final String PROPERTY_MATERIAL_LUT = "luciora.materialLut";
    public static final String PROPERTY_PBR_FORMAT = "luciora.pbr.format";
    public static final String PROPERTY_PRESENTATION_LATENCY = "luciora.presentation.latency";
    public static final String PROPERTY_BACK_BUFFER_COUNT = "luciora.presentation.backBufferCount";
    public static final String PROPERTY_RHI_VALIDATION = "luciora.rhi.validation";
    public static final String PROPERTY_SINGLE_THREAD = "luciora.render.singleThread";

    public static final String DEFAULT_WORLD_PIPELINE = "luciora:vanilla";
    private static final Pattern PIPELINE_ID = Pattern.compile("[a-z0-9_.-]+:[a-z0-9/._-]+");
    private static final int MAX_PIPELINE_ID_LENGTH = 63;
    private static final Gson JSON = new GsonBuilder().setStrictness(Strictness.STRICT).create();
    private static final Gson PRETTY_JSON = new GsonBuilder().setStrictness(Strictness.STRICT).setPrettyPrinting().create();

    private static final class Startup {
        private static final Availability AVAILABILITY = detectRuntimeAvailability();
        private static final Loaded LOADED = loadStartup();
        private static final LucioraConfig INSTANCE = LOADED.config();

        private record Loaded(LucioraConfig config, boolean legacyBackend) {
        }

        private static Availability detectRuntimeAvailability() {
            try {
                return NativeLibraryLocator.checkRuntime(
                    NativePlatform.current(),
                    System.getProperty("luciora.native.dir"),
                    LucioraConfig.class.getClassLoader());
            } catch (UnsupportedOperationException unsupported) {
                return new Availability(false, unsupported.getMessage());
            }
        }

        private static Loaded loadStartup() {
            var loader = FabricLoader.getInstance();
            var warn = (Consumer<String>) LoggerFactory.getLogger("luciora")::warn;
            if (!loader.isModLoaded("luciora")) {
                return new Loaded(load(null, System.getProperties(), GraphicsApiSelection.Selection.UNSPECIFIED, warn), false);
            }
            GraphicsApiSelection.Selection selection = GraphicsApiSelection.Selection.UNSPECIFIED;
            try {
                selection = GraphicsApiSelection.resolve(loader.getGameDir(), loader.getLaunchArguments(true), AVAILABILITY);
            } catch (IOException failure) {
                warn.accept("Cannot read Minecraft graphics preference, using vanilla backends: " + failure.getMessage());
            }
            Path configFile = loader.getConfigDir().resolve("luciora.json");
            var config = load(configFile, System.getProperties(), selection, warn);
            boolean legacy = System.getProperty(PROPERTY_BACKEND) == null
                && selection.backend() == null
                && !"mojang".equals(config.backend());
            return new Loaded(config, legacy);
        }
    }

    private static volatile String savedWorldPipeline;
    private static volatile String livePbrFormat;
    private static volatile String liveMaterialLut;

    public static Availability runtimeAvailability() {
        return Startup.AVAILABILITY;
    }

    public static boolean usesLegacyBackend() {
        return Startup.LOADED.legacyBackend();
    }

    public static LucioraConfig current() {
        return Startup.INSTANCE;
    }

    public static Path configPath(Path gameDirectory) {
        return Objects.requireNonNull(gameDirectory, "gameDirectory").resolve("config").resolve("luciora.json");
    }

    public static boolean isValidPipelineId(String value) {
        return value != null && value.length() <= MAX_PIPELINE_ID_LENGTH && PIPELINE_ID.matcher(value).matches();
    }

    public static String savedWorldPipeline() {
        String current = savedWorldPipeline;
        return current != null ? current : current().worldPipeline();
    }

    public static boolean isWorldPipelineRestartRequired() {
        return System.getProperty(PROPERTY_WORLD_PIPELINE) == null
            && !savedWorldPipeline().equals(current().worldPipeline());
    }

    public static String livePbrFormat() {
        String current = livePbrFormat;
        return current != null ? current : current().pbrFormat();
    }

    public static String liveMaterialLut() {
        String current = liveMaterialLut;
        return current != null ? current : current().materialLut();
    }

    static void resetLiveForTests() {
        savedWorldPipeline = null;
        livePbrFormat = null;
        liveMaterialLut = null;
    }

    public static void saveWorldPipeline(Path gameDirectory, String pipelineId) throws IOException {
        if (!isValidPipelineId(pipelineId)) {
            throw new IllegalArgumentException("Invalid world pipeline '" + pipelineId + "'");
        }
        updateFile(gameDirectory, root -> root.addProperty("worldPipeline", pipelineId));
        savedWorldPipeline = pipelineId;
    }

    public static void savePresentationLatency(Path gameDirectory, PresentationLatency latency) throws IOException {
        Objects.requireNonNull(latency, "latency");
        updateFile(gameDirectory, root -> root.addProperty("presentationLatency", latency.id()));
    }

    public static void saveBackBufferCount(Path gameDirectory, int count) throws IOException {
        if (count != 0 && count != 2 && count != 3) {
            throw new IllegalArgumentException("Invalid backBufferCount " + count + " (expected 0, 2, or 3)");
        }
        updateFile(gameDirectory, root -> root.addProperty("backBufferCount", count));
    }

    public static void savePbrFormat(Path gameDirectory, String format) throws IOException {
        if (!"labpbr".equals(format) && !"oldpbr".equals(format)) {
            throw new IllegalArgumentException("Invalid pbrFormat '" + format + "' (expected labpbr or oldpbr)");
        }
        updateFile(gameDirectory, root -> root.addProperty("pbrFormat", format));
        livePbrFormat = format;
    }

    public static void saveMaterialLut(Path gameDirectory, String mode) throws IOException {
        if (!"full".equals(mode) && !"gcd".equals(mode)) {
            throw new IllegalArgumentException("Invalid materialLut '" + mode + "' (expected full or gcd)");
        }
        updateFile(gameDirectory, root -> root.addProperty("materialLut", mode));
        liveMaterialLut = mode;
    }

    /**
     * Removes the legacy backend key when the player explicitly chooses a graphics backend in Minecraft settings.
     */
    public static void clearLegacyBackend(Path gameDirectory) throws IOException {
        Path path = configPath(gameDirectory);
        if (!Files.exists(path)) {
            return;
        }
        JsonObject root = readStrictObject(path);
        if (root.remove("backend") != null) {
            writeAtomic(path, root);
        }
    }

    private static void updateFile(Path gameDirectory, Consumer<JsonObject> mutator) throws IOException {
        Path path = configPath(gameDirectory);
        JsonObject root = Files.exists(path) ? readStrictObject(path) : defaultJson();
        mutator.accept(root);
        writeAtomic(path, root);
    }

    private static JsonObject defaultJson() {
        var root = new JsonObject();
        root.addProperty("worldPipeline", DEFAULT_WORLD_PIPELINE);
        root.addProperty("managedWorld", true);
        root.addProperty("materialLut", "full");
        root.addProperty("pbrFormat", "labpbr");
        root.addProperty("presentationLatency", PresentationLatency.AUTO.id());
        root.addProperty("rhiValidation", false);
        root.addProperty("singleThread", false);
        root.addProperty("backBufferCount", 0);
        return root;
    }

    private static JsonObject readStrictObject(Path path) throws IOException {
        try (var reader = Files.newBufferedReader(path, StandardCharsets.UTF_8)) {
            JsonElement parsed = JSON.fromJson(reader, JsonElement.class);
            if (parsed == null || !parsed.isJsonObject()) {
                throw new IllegalArgumentException("Expected a JSON object in " + path);
            }
            return parsed.getAsJsonObject();
        }
    }

    private static void writeAtomic(Path path, JsonObject root) throws IOException {
        Path parent = path.getParent();
        if (parent != null) {
            Files.createDirectories(parent);
        }
        Path tmp = Files.createTempFile(parent, "luciora-", ".tmp");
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
    }

    static LucioraConfig load(Path path, Properties properties, Consumer<String> warn) {
        return load(path, properties, GraphicsApiSelection.Selection.UNSPECIFIED, warn);
    }

    static LucioraConfig load(Path path, Properties properties, GraphicsApiSelection.Selection apiSelection, Consumer<String> warn) {
        var data = new JsonObject();
        if (path != null && Files.exists(path)) {
            try (var input = Files.newBufferedReader(path, StandardCharsets.UTF_8)) {
                var parsed = JSON.fromJson(input, JsonObject.class);
                if (parsed == null) {
                    warn.accept("Expected an object in " + path);
                } else {
                    data = parsed;
                }
            } catch (IOException | JsonParseException failure) {
                warn.accept("Cannot load " + path + " " + failure.getMessage());
            }
        }
        var options = new Options(data, properties, warn);
        String backend = resolveBackend(options, data, properties, apiSelection);
        boolean managed = options.flag("managedWorld", PROPERTY_MANAGED_WORLD, true);
        return new LucioraConfig(
            backend,
            options.pipelineId("worldPipeline", PROPERTY_WORLD_PIPELINE, DEFAULT_WORLD_PIPELINE),
            managed && !"mojang".equals(backend),
            options.choice("materialLut", PROPERTY_MATERIAL_LUT, "full", "gcd"),
            options.choice("pbrFormat", PROPERTY_PBR_FORMAT, "labpbr", "oldpbr"),
            PresentationLatency.parse(options.choice("presentationLatency", PROPERTY_PRESENTATION_LATENCY, "auto", "low", "off", "reflex", "reflex_boost")),
            options.flag("rhiValidation", PROPERTY_RHI_VALIDATION, false),
            options.flag("singleThread", PROPERTY_SINGLE_THREAD, false),
            options.buffers());
    }

    private static String resolveBackend(Options options, JsonObject data, Properties properties, GraphicsApiSelection.Selection apiSelection) {
        if (properties.containsKey(PROPERTY_BACKEND)) {
            return options.choice("backend", PROPERTY_BACKEND, "mojang", "d3d12", "vulkan");
        }
        if (apiSelection != null && apiSelection.source() == GraphicsApiSelection.Source.CLI_LUCIORA) {
            return apiSelection.backend().propertyValue();
        }
        if (apiSelection != null && apiSelection.source() == GraphicsApiSelection.Source.OPTIONS_LUCIORA) {
            return apiSelection.backend().propertyValue();
        }
        if (data.has("backend")) {
            return options.choice("backend", PROPERTY_BACKEND, "mojang", "d3d12", "vulkan");
        }
        return "mojang";
    }

    private record Options(JsonObject data, Properties properties, Consumer<String> warn) {
        private String value(String key, String property, boolean bool) {
            String override = properties.getProperty(property);
            if (override != null) {
                return override;
            }
            if (!data.has(key)) {
                return null;
            }
            var field = data.get(key);
            if (field.isJsonPrimitive() && (bool ? field.getAsJsonPrimitive().isBoolean() : field.getAsJsonPrimitive().isString())) {
                return field.getAsString();
            }
            return "";
        }

        private String choice(String key, String property, String fallback, String... choices) {
            String selected = value(key, property, false);
            if (selected == null || selected.equals(fallback)) {
                return fallback;
            }
            if (Set.of(choices).contains(selected)) {
                return selected;
            }
            invalid(key, property, fallback);
            return fallback;
        }

        private String pipelineId(String key, String property, String fallback) {
            String selected = value(key, property, false);
            if (selected == null || selected.equals(fallback)) {
                return fallback;
            }
            if (isValidPipelineId(selected)) {
                return selected;
            }
            invalid(key, property, fallback);
            return fallback;
        }

        private boolean flag(String key, String property, boolean fallback) {
            String selected = value(key, property, true);
            if (selected == null) {
                return fallback;
            }
            if (selected.equalsIgnoreCase("true") || selected.equalsIgnoreCase("false")) {
                return Boolean.parseBoolean(selected);
            }
            invalid(key, property, fallback);
            return fallback;
        }

        private void invalid(String key, String property, Object fallback) {
            warn.accept("Invalid " + (properties.containsKey(property) ? property : "luciora.json " + key) + ", using " + fallback);
        }

        private int buffers() {
            String override = properties.getProperty(PROPERTY_BACK_BUFFER_COUNT);
            if (override != null) {
                Integer parsed = parseBufferText(override);
                if (parsed != null) {
                    return parsed;
                }
                warn.accept("Invalid " + PROPERTY_BACK_BUFFER_COUNT + ", using 0 (auto)");
                return 0;
            }
            var count = data.get("backBufferCount");
            if (count == null) {
                return 0;
            }
            if (count.isJsonPrimitive()) {
                var primitive = count.getAsJsonPrimitive();
                if (primitive.isNumber() && Set.of("0", "2", "3").contains(primitive.getAsString())) {
                    return primitive.getAsInt();
                }
                if (primitive.isString() && "auto".equals(primitive.getAsString())) {
                    return 0;
                }
            }
            warn.accept("Invalid luciora.json backBufferCount, using 0 (auto)");
            return 0;
        }

        private static Integer parseBufferText(String value) {
            return switch (value) {
                case "auto", "0" -> 0;
                case "2" -> 2;
                case "3" -> 3;
                default -> null;
            };
        }
    }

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
                default ->
                    throw new IllegalArgumentException("Invalid presentationLatency '" + value + "' (auto, low, off, reflex, reflex_boost)");
            };
        }
    }
}
