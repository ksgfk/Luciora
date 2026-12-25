package dev.luciora.client.rhi;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.google.gson.JsonArray;
import com.google.gson.JsonObject;
import dev.luciora.bridge.NativePlatform;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;

import org.junit.jupiter.api.BeforeEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

final class RhiNativeManifestTest {
    private static final NativePlatform PLATFORM = NativePlatform.current();

    @TempDir
    Path root;
    private JsonObject manifest;
    private Path stage;

    @BeforeEach
    void createFixture() throws IOException {
        stage = Files.createDirectory(root.resolve("stage"));
        manifest = new JsonObject();
        manifest.addProperty("schemaVersion", 3);
        manifest.addProperty("platform", PLATFORM.id());
        manifest.addProperty("abiVersion", NativeManifest.ABI_VERSION);
        manifest.addProperty("abiInfoSize", NativeManifest.ABI_INFO_SIZE);
        manifest.addProperty("buildId", "a".repeat(64));
        manifest.addProperty("radrayCommit", "b".repeat(40));
        manifest.addProperty("luisaCommit", "c".repeat(40));
        manifest.addProperty("radrayDirty", false);
        manifest.addProperty("configuration", "Release");
        manifest.addProperty("crt", PLATFORM.id().startsWith("windows") ? "MD" : "gnu");
        manifest.addProperty("profilerEnabled", false);
        manifest.addProperty("toolchain", "Clang");
        manifest.add("files", entries(List.of(PLATFORM.runtimeLibrary())));
        manifest.add("companions", entries(PLATFORM.compilerLibraries()));
        writePayload(stage, manifest);
    }

    private static JsonArray entries(List<String> paths) {
        var array = new JsonArray();
        for (String path : paths) {
            byte[] data = path.getBytes(StandardCharsets.UTF_8);
            var entry = new JsonObject();
            entry.addProperty("path", path);
            entry.addProperty("size", data.length);
            entry.addProperty("sha256", dev.luciora.bridge.NativeManifest.sha256(data));
            array.add(entry);
        }
        return array;
    }

    private static void writePayload(Path directory, JsonObject manifest) throws IOException {
        for (String group : List.of("files", "companions")) {
            for (var element : manifest.getAsJsonArray(group)) {
                String path = element.getAsJsonObject().get("path").getAsString();
                Files.writeString(directory.resolve(path), path);
            }
        }
        Files.writeString(directory.resolve("native-manifest.json"), manifest.toString());
    }

    @Test
    void acceptsAbi80ManifestAndRejectsDriftOrUnexpectedFields() {
        var parsed = NativeManifest.parse(manifest.toString().getBytes(StandardCharsets.UTF_8));
        assertEquals(80, parsed.abiVersion());
        assertEquals(248, parsed.abiInfoSize());
        assertEquals(PLATFORM.runtimeLibrary(), parsed.library().path());
        assertEquals(PLATFORM.compilerLibraries().size(), parsed.companions().size());

        var oldAbi = manifest.deepCopy();
        oldAbi.addProperty("abiVersion", 79);
        assertThrows(IllegalArgumentException.class, () -> NativeManifest.parse(oldAbi.toString().getBytes(StandardCharsets.UTF_8)));

        var extra = manifest.deepCopy();
        extra.addProperty("unexpected", true);
        assertThrows(IllegalArgumentException.class, () -> NativeManifest.parse(extra.toString().getBytes(StandardCharsets.UTF_8)));

        var badPath = manifest.deepCopy();
        badPath.getAsJsonArray("companions").get(0).getAsJsonObject().addProperty("path", "../evil.dll");
        assertThrows(IllegalArgumentException.class, () -> NativeManifest.parse(badPath.toString().getBytes(StandardCharsets.UTF_8)));

        var duplicate = manifest.deepCopy();
        duplicate.getAsJsonArray("companions").get(1).getAsJsonObject().addProperty("path", PLATFORM.compilerLibraries().getFirst());
        assertThrows(IllegalArgumentException.class, () -> NativeManifest.parse(duplicate.toString().getBytes(StandardCharsets.UTF_8)));
    }

    @Test
    void locatorVerifiesHashesAndReusesRawManifestCache() throws IOException {
        Path gameDir = Files.createDirectory(root.resolve("game"));
        String previous = System.getProperty("luciora.rhi.dir");
        try {
            System.setProperty("luciora.rhi.dir", stage.toString());
            var locator = new NativeLibraryLocator(gameDir, null);
            assertTrue(locator.availability().available());
            var first = locator.locate().orElseThrow();
            assertEquals(PLATFORM.runtimeLibrary(), first.libraryPath().getFileName().toString());
            assertTrue(Files.isRegularFile(first.libraryPath()));
            var second = locator.locate().orElseThrow();
            assertEquals(first.libraryPath(), second.libraryPath());

            Path companion = stage.resolve(PLATFORM.compilerLibraries().getFirst());
            String original = Files.readString(companion);
            Files.writeString(companion, "X".repeat(original.length()));
            Path freshGameDir = Files.createDirectory(root.resolve("game-tampered"));
            assertThrows(IOException.class, () -> new NativeLibraryLocator(freshGameDir, null).locate());

            Path cachedCompanion = first.libraryPath().getParent().resolve(PLATFORM.compilerLibraries().getFirst());
            Files.writeString(cachedCompanion, "Y".repeat(original.length()));
            assertThrows(IOException.class, locator::locate);

            Files.writeString(companion, original);
            Files.writeString(stage.resolve(PLATFORM.runtimeLibrary()), "short");
            assertFalse(locator.availability().available());
        } finally {
            if (previous == null) {
                System.clearProperty("luciora.rhi.dir");
            } else {
                System.setProperty("luciora.rhi.dir", previous);
            }
        }
    }
}
