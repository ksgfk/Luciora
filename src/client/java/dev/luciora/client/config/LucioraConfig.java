package dev.luciora.client.config;

import com.google.gson.Gson;
import com.google.gson.GsonBuilder;
import com.google.gson.JsonObject;
import com.google.gson.JsonParseException;
import com.google.gson.JsonParser;
import dev.luciora.bridge.GraphicsBackend;
import dev.luciora.client.reflex.ReflexMode;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Locale;
import java.util.Objects;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import static java.nio.file.StandardCopyOption.ATOMIC_MOVE;
import static java.nio.file.StandardCopyOption.REPLACE_EXISTING;

public final class LucioraConfig {
    private static final Logger LOGGER = LoggerFactory.getLogger("Luciora");
    private static final Gson GSON = new GsonBuilder().setPrettyPrinting().create();
    private final Path file;
    private final JsonObject root;
    private final Graphics graphics;
    private final Reflex reflex;

    public enum ReflexOverlayMode { OFF, STATS, CHART }

    public static final class Graphics {
        private final GraphicsBackend active;
        private final boolean overridden;
        private GraphicsBackend preferred;

        private Graphics(JsonObject values, GraphicsBackend override) {
            preferred = readEnum(values, "backend", GraphicsBackend.VULKAN);
            overridden = override != null;
            active = overridden ? override : preferred;
        }

        public GraphicsBackend active() { return active; }
        public GraphicsBackend selected() { return overridden ? active : preferred; }
        public boolean overridden() { return overridden; }

        public void select(GraphicsBackend backend) {
            if (overridden) throw new IllegalStateException("Graphics backend fixed by luciora.backend");
            preferred = Objects.requireNonNull(backend, "backend");
        }
    }

    public static final class Reflex {
        private final boolean startupPcl;
        private ReflexMode mode;
        private ReflexOverlayMode overlay;
        private boolean flash;
        private boolean pcl;

        private Reflex(JsonObject values) {
            mode = readEnum(values, "mode", ReflexMode.ON);
            overlay = readEnum(values, "overlay", ReflexOverlayMode.OFF);
            flash = readBoolean(values, "flash");
            startupPcl = readBoolean(values, "pcl");
            pcl = startupPcl;
        }

        public ReflexMode mode() { return mode; }
        public ReflexOverlayMode overlay() { return overlay; }
        public boolean flash() { return flash; }
        public boolean pcl() { return pcl; }
        public boolean startupPcl() { return startupPcl; }

        public void setMode(ReflexMode mode) { this.mode = Objects.requireNonNull(mode, "mode"); }
        public void setOverlay(ReflexOverlayMode overlay) { this.overlay = Objects.requireNonNull(overlay, "overlay"); }
        public void setFlash(boolean flash) { this.flash = flash; }
        public void setPcl(boolean pcl) { this.pcl = pcl; }
    }

    public LucioraConfig() {
        this(null, new JsonObject(), null);
    }

    private LucioraConfig(Path file, JsonObject root, GraphicsBackend override) {
        this.file = file;
        this.root = root;
        if (!root.has("version")) root.addProperty("version", 1);
        graphics = new Graphics(section("graphics"), override);
        reflex = new Reflex(section("reflex"));
    }

    public Graphics graphics() { return graphics; }
    public Reflex reflex() { return reflex; }

    public boolean isRestartRequired() {
        return graphics.selected() != graphics.active() || reflex.pcl() != reflex.startupPcl();
    }

    public static LucioraConfig load(Path configDir, String backendOverride) {
        Path file = configDir.resolve("luciora.json");
        var override = backendOverride == null || backendOverride.isBlank() ? null
                : GraphicsBackend.valueOf(backendOverride.trim().toUpperCase(Locale.ROOT));
        if (Files.notExists(file)) {
            var config = new LucioraConfig(file, new JsonObject(), override);
            config.save();
            return config;
        }
        try {
            var json = JsonParser.parseString(Files.readString(file));
            if (!json.isJsonObject()) throw new JsonParseException("Expected a JSON object");
            return new LucioraConfig(file, json.getAsJsonObject(), override);
        } catch (IOException | JsonParseException failure) {
            // Later UI changes must not overwrite a file we could not read.
            LOGGER.warn("Failed to load {}; using in-memory defaults", file, failure);
            return new LucioraConfig(null, new JsonObject(), override);
        }
    }

    private JsonObject section(String key) {
        var value = root.get(key);
        if (value != null && value.isJsonObject()) return value.getAsJsonObject();
        if (value != null) LOGGER.warn("Invalid {} section in {}; using defaults", key, file);
        var section = new JsonObject();
        root.add(key, section);
        return section;
    }

    private static <T extends Enum<T>> T readEnum(JsonObject values, String key, T fallback) {
        var value = values.get(key);
        if (value == null) return fallback;
        if (value.isJsonPrimitive() && value.getAsJsonPrimitive().isString()) {
            String name = value.getAsString().trim();
            for (T option : fallback.getDeclaringClass().getEnumConstants()) {
                if (option.name().equalsIgnoreCase(name)) return option;
            }
        }
        LOGGER.warn("Invalid Luciora {}; using {}", key, fallback);
        return fallback;
    }

    private static boolean readBoolean(JsonObject values, String key) {
        var value = values.get(key);
        if (value == null) return false;
        if (value.isJsonPrimitive() && value.getAsJsonPrimitive().isBoolean()) return value.getAsBoolean();
        LOGGER.warn("Invalid Luciora {}; using false", key);
        return false;
    }

    public void save() {
        if (file == null) return;
        // Persist the user's preference even when this launch forces another backend.
        root.getAsJsonObject("graphics").addProperty("backend", graphics.preferred.name());
        var values = root.getAsJsonObject("reflex");
        values.addProperty("mode", reflex.mode().name());
        values.addProperty("overlay", reflex.overlay().name());
        values.addProperty("flash", reflex.flash());
        values.addProperty("pcl", reflex.pcl());
        try {
            Path dir = Files.createDirectories(file.toAbsolutePath().getParent());
            Path temp = Files.createTempFile(dir, "luciora-", ".tmp");
            try {
                Files.writeString(temp, GSON.toJson(root) + "\n");
                Files.move(temp, file, ATOMIC_MOVE, REPLACE_EXISTING);
            } finally {
                Files.deleteIfExists(temp);
            }
        } catch (IOException failure) {
            LOGGER.warn("Failed to save {}", file, failure);
        }
    }
}
