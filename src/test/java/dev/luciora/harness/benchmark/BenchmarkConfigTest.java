package dev.luciora.harness.benchmark;

import static org.junit.jupiter.api.Assertions.assertDoesNotThrow;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;

import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

final class BenchmarkConfigTest {
    private static String configJson(String sourceField, String mode) {
        String sourceEntry = sourceField == null ? "" : "\"source\": " + sourceField + ", ";
        return "{"
            + "\"save\": \"world\", "
            + sourceEntry
            + "\"mode\": \"" + mode + "\", "
            + "\"distance\": 12, \"simulation\": 8, \"width\": 1920, \"height\": 1080, "
            + "\"improvedTransparency\": false, \"commands\": [], \"route\": [[0, 64, 0], [16, 64, 0]], "
            + "\"yaw\": 0, \"pitch\": 0, \"steadySeconds\": 5, \"flightSeconds\": 5, \"rebuildOnly\": false"
            + "}";
    }

    @Test
    void acceptsVanillaOrOmittedSourceAndRejectsUnsupportedSources(@TempDir Path directory) throws IOException {
        var vanilla = Benchmark.parseConfig(configJson("\"vanilla\"", "luciora-native"));
        assertEquals("vanilla", vanilla.source());
        assertEquals("luciora-native", vanilla.mode());

        var omitted = Benchmark.parseConfig(configJson(null, "reference"));
        assertNull(omitted.source());
        assertEquals("reference", omitted.mode());

        for (String unsupported : List.of("\"sodium\"", "\"\"", "\"   \"", "\"iris\"", "\"VANILLA\"")) {
            assertThrows(IllegalArgumentException.class,
                () -> Benchmark.parseConfig(configJson(unsupported, "luciora-native")),
                () -> "Expected rejection for source=" + unsupported);
        }

        assertThrows(IllegalArgumentException.class, () -> Benchmark.parseConfig("{}"));

        // Obsolete benchmark configs must fail fast during initialize() before Fabric/world setup.
        Path obsoleteConfig = directory.resolve("config.json");
        Files.writeString(obsoleteConfig, configJson("\"sodium\"", "luciora-native"));
        assertThrows(IllegalArgumentException.class, () -> Benchmark.initialize(obsoleteConfig));
    }

    @Test
    void validateEnvironmentRejectsSodiumSelectorLoadedModAndClasspathMismatches() {
        var nativeConfig = Benchmark.parseConfig(configJson("\"vanilla\"", "luciora-native"));
        var javaConfig = Benchmark.parseConfig(configJson(null, "luciora-java"));
        var referenceConfig = Benchmark.parseConfig(configJson("\"vanilla\"", "reference"));

        assertDoesNotThrow(() -> Benchmark.validateEnvironment(nativeConfig, true, true, null, false));
        assertDoesNotThrow(() -> Benchmark.validateEnvironment(nativeConfig, true, true, "false", false));
        assertDoesNotThrow(() -> Benchmark.validateEnvironment(javaConfig, true, false, null, false));
        assertDoesNotThrow(() -> Benchmark.validateEnvironment(referenceConfig, false, false, null, false));

        for (String rejected : List.of("true", "TRUE", "", "1", "yes")) {
            assertThrows(IllegalArgumentException.class,
                () -> Benchmark.validateEnvironment(nativeConfig, true, true, rejected, false));
        }

        assertThrows(IllegalStateException.class,
            () -> Benchmark.validateEnvironment(nativeConfig, true, true, null, true));
        assertThrows(IllegalStateException.class,
            () -> Benchmark.validateEnvironment(nativeConfig, true, true, "false", true));

        assertThrows(IllegalStateException.class,
            () -> Benchmark.validateEnvironment(nativeConfig, true, false, null, false));
        assertThrows(IllegalStateException.class,
            () -> Benchmark.validateEnvironment(referenceConfig, true, false, null, false));
    }
}
