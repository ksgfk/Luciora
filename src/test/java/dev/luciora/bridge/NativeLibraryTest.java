package dev.luciora.bridge;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.util.HexFormat;
import java.util.concurrent.TimeUnit;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.condition.EnabledOnOs;
import org.junit.jupiter.api.condition.OS;
import org.junit.jupiter.api.io.TempDir;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.junit.jupiter.api.Assertions.fail;

@EnabledOnOs(OS.WINDOWS)
class NativeLibraryTest {
    @Test
    void developmentLoadsOnceFromBuildDirectory(@TempDir Path cache) throws Exception {
        var lookup = NativeLibrary.load(cache);
        assertTrue(lookup.find("luciora_runtime_create").isPresent());
        assertSame(lookup, NativeLibrary.load(cache));
        try (var files = Files.list(cache)) {
            assertEquals(0, files.count());
        }
    }

    @Test
    void productionLoadsAndRepairsTheWholeBundle(@TempDir Path cache) throws Exception {
        Path build = Path.of(System.getProperty("luciora.runtime")).getParent();
        var bundle = MessageDigest.getInstance("SHA-256");
        var sha = MessageDigest.getInstance("SHA-256");
        assertEquals(8, NativeLibrary.LIBRARIES.size());
        for (String name : NativeLibrary.LIBRARIES) {
            bundle.update(name.getBytes(StandardCharsets.UTF_8));
            bundle.update((byte) 0);
            bundle.update(sha.digest(Files.readAllBytes(build.resolve(name))));
        }
        Path dir = cache.resolve("windows-x64").resolve(HexFormat.of().formatHex(bundle.digest()));
        runProbe(cache);
        checkBundle(build, dir);
        Path main = dir.resolve("luciora-runtime.dll");
        var timestamp = Files.getLastModifiedTime(main);
        Files.writeString(dir.resolve("luisa-dsl.dll"), "corrupt");
        Files.delete(dir.resolve("luisa-xir.dll"));
        runProbe(cache);
        checkBundle(build, dir);
        assertEquals(timestamp, Files.getLastModifiedTime(main));
    }

    private static void checkBundle(Path build, Path dir) throws Exception {
        for (String name : NativeLibrary.LIBRARIES) assertEquals(-1, Files.mismatch(build.resolve(name), dir.resolve(name)), name);
        try (var files = Files.list(dir)) {
            assertEquals(8, files.count());
        }
    }

    private static void runProbe(Path cache) throws Exception {
        var classes = Path.of(NativeLibraryProbe.class.getProtectionDomain().getCodeSource().getLocation().toURI());
        String classPath = System.getProperty("luciora.productionJar") + File.pathSeparator + classes;
        Path java = Path.of(System.getProperty("java.home"), "bin", "java.exe");
        Path log = cache.resolve("probe.log");
        Process probe = new ProcessBuilder(java.toString(), "--enable-native-access=ALL-UNNAMED", "-cp", classPath,
                NativeLibraryProbe.class.getName(), cache.toString()).directory(cache.toFile())
                .redirectErrorStream(true).redirectOutput(log.toFile()).start();
        if (!probe.waitFor(60, TimeUnit.SECONDS)) {
            probe.destroyForcibly().waitFor();
            fail("Production native load timed out");
        }
        assertEquals(0, probe.exitValue(), Files.readString(log));
    }
}
