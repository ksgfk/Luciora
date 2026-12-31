package dev.luciora.client.config;

import dev.luciora.client.reflex.ReflexMode;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Locale;
import java.util.Properties;
import net.fabricmc.loader.api.FabricLoader;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

public final class ReflexConfig {
    private static final Logger LOGGER = LoggerFactory.getLogger("Luciora");
    private final Path file = FabricLoader.getInstance().getConfigDir().resolve("luciora-reflex.properties");
    public ReflexMode mode = ReflexMode.OFF;
    public boolean chart;
    public boolean flash;
    public boolean pcl;

    public ReflexConfig() {
        Properties values = new Properties();
        if (Files.isRegularFile(file)) {
            try (var input = Files.newInputStream(file)) {
                values.load(input);
            } catch (IOException | IllegalArgumentException failure) {
                LOGGER.warn("Failed to load {}", file, failure);
            }
        }
        try {
            mode = ReflexMode.valueOf(values.getProperty("mode", "OFF").toUpperCase(Locale.ROOT));
        } catch (IllegalArgumentException failure) {
            LOGGER.warn("Unknown Reflex mode; using OFF");
        }
        chart = Boolean.parseBoolean(values.getProperty("chart"));
        flash = Boolean.parseBoolean(values.getProperty("flash"));
        pcl = Boolean.parseBoolean(values.getProperty("pcl"));
        if (!Files.exists(file)) save();
    }

    public void save() {
        Properties values = new Properties();
        values.setProperty("mode", mode.name());
        values.setProperty("chart", Boolean.toString(chart));
        values.setProperty("flash", Boolean.toString(flash));
        values.setProperty("pcl", Boolean.toString(pcl));
        try {
            Files.createDirectories(file.getParent());
            try (var output = Files.newOutputStream(file)) {
                values.store(output, "Luciora Reflex: OFF / ON / ON_BOOST; pcl requires restart on Windows");
            }
        } catch (IOException failure) {
            LOGGER.warn("Failed to save {}", file, failure);
        }
    }
}
