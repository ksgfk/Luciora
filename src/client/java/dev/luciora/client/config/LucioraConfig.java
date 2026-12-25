package dev.luciora.client.config;

import com.google.gson.Gson;
import com.google.gson.GsonBuilder;
import com.google.gson.JsonObject;
import com.google.gson.JsonParseException;
import com.google.gson.Strictness;
import dev.luciora.client.rhi.NativeRenderer;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Locale;
import java.util.Properties;
import java.util.Set;
import java.util.function.Consumer;
import java.util.regex.Pattern;

import net.fabricmc.loader.api.FabricLoader;
import org.slf4j.LoggerFactory;

/**
 * One immutable startup snapshot, shared by Mixin admission and device creation.
 */
public record LucioraConfig(String backend, String worldPipeline, boolean managedWorld, String materialLut,
                            String pbrFormat, PresentationLatency presentationLatency, boolean rhiValidation,
                            boolean singleThread, int backBufferCount) {
    public static final String PROPERTY_PRESENTATION_LATENCY = "luciora.presentation.latency";
    public static final String DEFAULT_WORLD_PIPELINE = "luciora:vanilla";
    private static final Pattern PIPELINE_ID = Pattern.compile("[a-z0-9_.-]+:[a-z0-9/._-]+");
    private static final int MAX_PIPELINE_ID_LENGTH = 63;
    private static final Gson JSON = new GsonBuilder().setStrictness(Strictness.STRICT).create();

    private static final class Startup {
        private static final LucioraConfig INSTANCE = load(!FabricLoader.getInstance().isModLoaded("luciora") ? null : FabricLoader.getInstance().getConfigDir().resolve("luciora.json"), System.getProperties(), LoggerFactory.getLogger("luciora")::warn);
    }

    public static LucioraConfig current() {
        return Startup.INSTANCE;
    }

    static LucioraConfig load(Path path, Properties properties, Consumer<String> warn) {
        var data = new JsonObject();
        if (path != null && Files.exists(path)) {
            try (var input = Files.newBufferedReader(path)) {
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
        String backend = options.choice("backend", "luciora.rhi", "mojang", "d3d12", "vulkan");
        boolean managed = options.flag("managedWorld", "luciora.world.managed", true);
        return new LucioraConfig(backend, options.pipelineId("worldPipeline", "luciora.world.pipeline", DEFAULT_WORLD_PIPELINE), managed && !backend.equals("mojang"), options.choice("materialLut", "luciora.materialLut", "full", "gcd"), options.choice("pbrFormat", "luciora.pbr.format", "labpbr", "oldpbr"), PresentationLatency.parse(options.choice("presentationLatency", PROPERTY_PRESENTATION_LATENCY, "auto", "low", "off", "reflex", "reflex_boost")), options.flag("rhiValidation", "luciora.rhi.validation", false), options.flag("singleThread", "luciora.render.singleThread", false), options.buffers());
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
            if (selected.length() <= MAX_PIPELINE_ID_LENGTH && PIPELINE_ID.matcher(selected).matches()) {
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
            var count = data.get("backBufferCount");
            if (count == null) {
                return 0;
            }
            if (count.isJsonPrimitive() && count.getAsJsonPrimitive().isNumber() && Set.of("0", "2", "3").contains(count.getAsString())) {
                return count.getAsInt();
            }
            warn.accept("Invalid luciora.json backBufferCount, using 0 (auto)");
            return 0;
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
