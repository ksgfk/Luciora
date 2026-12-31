package dev.luciora.client.config;

import com.google.gson.Gson;
import com.google.gson.GsonBuilder;
import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParseException;
import com.google.gson.JsonParser;
import dev.luciora.client.reflex.ReflexMode;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Locale;
import java.util.Objects;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

public final class ReflexConfig {
    private static final Logger LOGGER = LoggerFactory.getLogger("Luciora");
    private static final Gson GSON = new GsonBuilder().setPrettyPrinting().create();
    private final Path file;
    private final boolean startupPcl;
    private ReflexMode mode;
    private ReflexOverlayMode overlay;
    private boolean flash;
    private boolean pcl;

    public ReflexConfig() {
        this(null, null);
    }

    private ReflexConfig(Path file, JsonObject values) {
        this.file = file;
        mode = parseEnum(values, "mode", ReflexMode.OFF);
        overlay = values != null && !values.has("overlay") && parseBoolean(values, "chart")
                ? ReflexOverlayMode.CHART : parseEnum(values, "overlay", ReflexOverlayMode.OFF);
        flash = parseBoolean(values, "flash");
        startupPcl = parseBoolean(values, "pcl");
        pcl = startupPcl;
    }

    public static ReflexConfig load(Path file) {
        Objects.requireNonNull(file, "file");
        JsonObject values = null;
        if (Files.isRegularFile(file)) {
            try (var input = Files.newBufferedReader(file, StandardCharsets.UTF_8)) {
                JsonElement root = JsonParser.parseReader(input);
                if (root != null && root.isJsonObject()) {
                    values = root.getAsJsonObject();
                } else if (root != null && !root.isJsonNull()) {
                    LOGGER.warn("Expected JSON object in {}; using defaults", file);
                }
            } catch (IOException | JsonParseException failure) {
                LOGGER.warn("Failed to load {}", file, failure);
            }
        }
        ReflexConfig config = new ReflexConfig(file, values);
        if (!Files.exists(file)) config.save();
        return config;
    }

    private static <T extends Enum<T>> T parseEnum(JsonObject values, String key, T fallback) {
        if (values == null || !values.has(key) || values.get(key).isJsonNull()) return fallback;
        JsonElement element = values.get(key);
        if (!element.isJsonPrimitive() || !element.getAsJsonPrimitive().isString()) {
            LOGGER.warn("Invalid Reflex {}; using {}", key, fallback);
            return fallback;
        }
        try {
            return Enum.valueOf(fallback.getDeclaringClass(), element.getAsString().toUpperCase(Locale.ROOT));
        } catch (IllegalArgumentException failure) {
            LOGGER.warn("Unknown Reflex {}; using {}", key, fallback);
            return fallback;
        }
    }

    private static boolean parseBoolean(JsonObject values, String key) {
        if (values == null || !values.has(key) || values.get(key).isJsonNull()) return false;
        JsonElement element = values.get(key);
        if (!element.isJsonPrimitive() || !element.getAsJsonPrimitive().isBoolean()) {
            LOGGER.warn("Invalid boolean for {}; using false", key);
            return false;
        }
        return element.getAsBoolean();
    }

    public ReflexMode mode() { return mode; }
    public ReflexOverlayMode overlay() { return overlay; }
    public boolean flash() { return flash; }
    public boolean pcl() { return pcl; }
    public boolean startupPcl() { return startupPcl; }
    public boolean isRestartRequired() { return pcl != startupPcl; }

    public void setMode(ReflexMode mode) {
        this.mode = Objects.requireNonNull(mode, "mode");
    }

    public void setOverlay(ReflexOverlayMode overlay) {
        this.overlay = Objects.requireNonNull(overlay, "overlay");
    }

    public void setFlash(boolean flash) {
        this.flash = flash;
    }

    public void setPcl(boolean pcl) {
        this.pcl = pcl;
    }

    public void save() {
        if (file == null) return;
        JsonObject values = new JsonObject();
        values.addProperty("mode", mode.name());
        values.addProperty("overlay", overlay.name());
        values.addProperty("flash", flash);
        values.addProperty("pcl", pcl);
        try {
            Path parent = file.getParent();
            if (parent != null) Files.createDirectories(parent);
            try (var output = Files.newBufferedWriter(file, StandardCharsets.UTF_8)) {
                GSON.toJson(values, output);
                output.write('\n');
            }
        } catch (IOException failure) {
            LOGGER.warn("Failed to save {}", file, failure);
        }
    }
}
