package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;

import com.google.gson.JsonArray;
import com.google.gson.JsonObject;
import org.junit.jupiter.api.BeforeEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

final class NativeManifestTest {
    private static final NativePlatform PLATFORM = NativePlatform.current();
    private static final List<String> LICENSES = List.of("licenses/LICENSE");

    @TempDir
    Path root;
    private JsonObject manifest;
    private Path snapshot;

    @BeforeEach
    void stageFixture() throws IOException {
        manifest = new JsonObject();
        manifest.addProperty("schemaVersion", 4);
        manifest.addProperty("abiVersion", 11);
        manifest.addProperty("abiInfoSize", 68);
        manifest.addProperty("platform", PLATFORM.id);
        manifest.addProperty("configuration", "Release");
        manifest.addProperty("crt", PLATFORM.crt("Release"));
        manifest.addProperty("profilerEnabled", false);
        manifest.addProperty("buildId", "a".repeat(64));
        manifest.addProperty("toolchain", "Clang");
        manifest.add("files", entries(List.of(PLATFORM.library)));
        manifest.add("licenses", entries(LICENSES));
        byte[] data = bytes(manifest);
        String id = NativeManifest.sha256(data);
        snapshot = Files.createDirectory(root.resolve(id));
        Files.write(snapshot.resolve("native-manifest.json"), data);
        Files.writeString(root.resolve("current.json"), "{\"schemaVersion\":1,\"contentId\":\"" + id + "\"}");
        for (String group : List.of("files", "licenses")) {
            for (var file : manifest.getAsJsonArray(group)) {
                String path = file.getAsJsonObject().get("path").getAsString();
                Path target = snapshot.resolve(path);
                Files.createDirectories(target.getParent());
                Files.writeString(target, path);
            }
        }
    }

    private static JsonArray entries(List<String> paths) {
        JsonArray entries = new JsonArray();
        for (String path : paths) {
            byte[] data = path.getBytes(StandardCharsets.UTF_8);
            JsonObject entry = new JsonObject();
            entry.addProperty("path", path);
            entry.addProperty("size", data.length);
            entry.addProperty("sha256", NativeManifest.sha256(data));
            entries.add(entry);
        }
        return entries;
    }

    private static byte[] bytes(JsonObject object) {
        return object.toString().getBytes(StandardCharsets.UTF_8);
    }

    private static void parse(JsonObject object) {
        byte[] data = bytes(object);
        NativeManifest.parse(data, NativeManifest.sha256(data), PLATFORM, false);
    }

    private static JsonObject packaged(JsonObject scene) {
        JsonObject wrapper = new JsonObject();
        wrapper.addProperty("schemaVersion", 5);
        wrapper.addProperty("platform", PLATFORM.id);
        wrapper.addProperty("configuration", "Release");
        wrapper.addProperty("crt", PLATFORM.crt("Release"));
        wrapper.addProperty("profilerEnabled", false);
        wrapper.add("scene", scene);
        return wrapper;
    }

    private NativeLibraryLocator locate() throws IOException {
        return NativeLibraryLocator.locate(PLATFORM, root.toString(), getClass().getClassLoader()).orElseThrow();
    }

    @Test
    void acceptsVerifiedStageAndLeavesItIntact() throws IOException {
        try (NativeLibraryLocator payload = locate()) {
            assertEquals(snapshot.resolve(PLATFORM.library).toRealPath(), payload.library());
        }
        assertTrue(Files.exists(snapshot.resolve(PLATFORM.library)));
    }

    @Test
    void rejectsEqualLengthTamperingBeforeLoading() throws IOException {
        for (String path : List.of(PLATFORM.library, LICENSES.getLast())) {
            Path target = snapshot.resolve(path);
            Files.writeString(target, "x".repeat(path.length()));
            assertThrows(IOException.class, this::locate);
            Files.writeString(target, path);
        }
    }

    @Test
    void checksPointerIdentityAndPaths() throws IOException {
        Files.writeString(snapshot.resolve("native-manifest.json"), manifest + " ");
        assertThrows(IllegalArgumentException.class, this::locate);
        Files.writeString(root.resolve("current.json"), "{\"schemaVersion\":1,\"contentId\":\"../bad\"}");
        assertThrows(IllegalArgumentException.class, this::locate);
        for (String path : List.of("../bad", "licenses/../bad", "licenses/./bad", "licenses/absolute:bad",
                "licenses/other\\bad", "licenses/license")) {
            JsonObject invalid = manifest.deepCopy();
            invalid.getAsJsonArray("licenses").add(entries(List.of(path)).get(0));
            assertThrows(IllegalArgumentException.class, () -> parse(invalid));
        }
    }

    @Test
    void rejectsAbiDriftAndUnsafeDistribution() {
        for (String key : List.of("abiVersion", "abiInfoSize", "schemaVersion")) {
            JsonObject invalid = manifest.deepCopy();
            invalid.addProperty(key, 99);
            assertThrows(IllegalArgumentException.class, () -> parse(invalid));
        }
        JsonObject legacy = manifest.deepCopy();
        legacy.addProperty("abiVersion", 8);
        assertThrows(IllegalArgumentException.class, () -> parse(legacy));
        JsonObject instrumented = manifest.deepCopy();
        instrumented.addProperty("profilerEnabled", true);
        byte[] instrumentedBytes = bytes(packaged(instrumented));
        assertThrows(IllegalArgumentException.class,
                () -> NativeManifest.parse(instrumentedBytes, NativeManifest.sha256(instrumentedBytes), PLATFORM, true));
        JsonObject extra = manifest.deepCopy();
        extra.add("additionalLibraries", new JsonArray());
        assertThrows(IllegalArgumentException.class, () -> parse(extra));
        JsonObject extraWrapper = packaged(manifest);
        extraWrapper.add("extra", new JsonArray());
        byte[] extraWrapperBytes = bytes(extraWrapper);
        assertThrows(IllegalArgumentException.class,
                () -> NativeManifest.parse(extraWrapperBytes, NativeManifest.sha256(extraWrapperBytes), PLATFORM, true));
        manifest.getAsJsonArray("licenses").remove(0);
        assertThrows(IllegalArgumentException.class, () -> parse(manifest));
    }

    @Test
    void extractsOnlyVerifiedPackagedLibrariesAndRemovesTemporaryFiles() throws IOException {
        try (URLClassLoader loader = new URLClassLoader(new URL[]{root.toUri().toURL()}, null)) {
            assertTrue(NativeLibraryLocator.locate(PLATFORM, null, loader).isEmpty());
            String prefix = "natives/" + PLATFORM.id + "/";
            String name = prefix + "native-manifest.json";
            JsonObject wrapper = packaged(manifest);
            byte[] wrapperBytes = bytes(wrapper);
            Files.createDirectories(root.resolve(prefix));
            Files.copy(snapshot.resolve(PLATFORM.library), root.resolve(prefix + PLATFORM.library));
            Files.write(root.resolve(name), wrapperBytes);
            Files.createDirectories(root.resolve("META-INF/licenses"));
            Files.move(snapshot.resolve("licenses"), root.resolve("META-INF/licenses/luciora-native"));
            JsonObject hashes = new JsonObject();
            hashes.addProperty(name, NativeManifest.sha256(wrapperBytes));
            Files.write(root.resolve("META-INF/luciora-native-hashes.json"), bytes(hashes));
            Path extracted;
            try (var payload = NativeLibraryLocator.locate(PLATFORM, "", root, loader).orElseThrow()) {
                extracted = payload.library();
                assertTrue(extracted.startsWith(root.resolve(".luciora/natives").resolve(PLATFORM.id).toRealPath()));
                assertArrayEquals(Files.readAllBytes(snapshot.resolve(PLATFORM.library)), Files.readAllBytes(extracted));
            }
            assertFalse(Files.exists(extracted.getParent()));
            Files.writeString(root.resolve(prefix + PLATFORM.library), "x".repeat(PLATFORM.library.length()));
            assertThrows(IOException.class, () -> NativeLibraryLocator.locate(PLATFORM, null, loader));
        }
    }
}
