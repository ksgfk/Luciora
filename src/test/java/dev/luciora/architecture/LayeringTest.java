package dev.luciora.architecture;

import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNull;

import dev.luciora.bridge.NativeBindings;
import dev.luciora.harness.HarnessClient;

import java.io.IOException;
import java.lang.classfile.ClassFile;
import java.lang.classfile.constantpool.Utf8Entry;
import java.net.URISyntaxException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;

import org.junit.jupiter.api.Test;

final class LayeringTest {
    @Test
    void keepsOptionalModsOffTheTestRuntime() {
        assertNull(getClass().getClassLoader().getResource("net/caffeinemc/mods/sodium/client/render/SodiumWorldRenderer.class"));
    }

    @Test
    void enforcesCompiledLayerBoundaries() throws Exception {
        Path production = classes(NativeBindings.class);
        check(production.resolve("diagnostics"), List.of("dev/luciora/bridge/", "dev/luciora/client/", "net/minecraft/", "com/mojang/", "net/fabricmc/", "net/caffeinemc/", "renderpearl/", "org/slf4j/", "org/apache/logging/"));
        check(production.resolve("bridge"), List.of("dev/luciora/client/", "net/minecraft/", "net/caffeinemc/", "renderpearl/"));
        check(production.resolve("client/renderpearl"), List.of("dev/luciora/client/terrain/", "dev/luciora/client/world/", "net/minecraft/client/model/geom/ModelPart"));
        check(production.resolve("client/rhi"), List.of("dev/luciora/client/renderpearl/", "dev/luciora/client/terrain/", "dev/luciora/client/world/", "net/minecraft/", "net/caffeinemc/"));
        check(production, List.of("dev/luciora/harness/"), production.resolve("client/mixin"));
        assertFalse(Files.exists(production.resolve("harness")));
        Path harness = classes(HarnessClient.class);
        assertFalse(Files.exists(harness.resolve("client")));
        check(harness.resolve("harness"), List.of("dev/luciora/client/", "dev/luciora/bridge/"), harness.resolve("harness/mixin"));
    }

    private static Path classes(Class<?> type) throws URISyntaxException {
        return Path.of(type.getProtectionDomain().getCodeSource().getLocation().toURI()).resolve("dev/luciora");
    }

    private static void check(Path directory, List<String> forbidden) throws IOException {
        check(directory, forbidden, null);
    }

    private static void check(Path directory, List<String> forbidden, Path mixins) throws IOException {
        try (var stream = Files.walk(directory)) {
            List<Path> files = stream.filter(path -> path.toString().endsWith(".class")).toList();
            assertFalse(files.isEmpty(), directory.toString());
            for (Path file : files) {
                for (var entry : ClassFile.of().parse(file).constantPool()) {
                    if (entry instanceof Utf8Entry text) {
                        String value = text.stringValue().replace('.', '/');
                        if (mixins != null && !file.startsWith(mixins)) {
                            assertFalse(value.contains("org/spongepowered/asm/mixin/") || value.contains("com/llamalad7/mixinextras/"), () -> file + " references " + value);
                        }
                        for (String prefix : forbidden) {
                            assertFalse(value.contains(prefix), () -> file + " references " + value);
                        }
                    }
                }
            }
        }
    }
}
