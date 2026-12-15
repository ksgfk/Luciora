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
    private static final List<String> LICENSES = List.of("licenses/RadRay/LICENSE",
            "licenses/radray_dxc/LICENSE.TXT", "licenses/radray_dxc/ThirdPartyNotices.txt");

    @TempDir
    Path root;
    private JsonObject manifest;
    private Path snapshot;

    @BeforeEach
    void stageFixture() throws IOException {
        manifest = new JsonObject();
        manifest.addProperty("schemaVersion", 3);
        manifest.addProperty("abiVersion", 1);
        manifest.addProperty("abiInfoSize", 16);
        manifest.addProperty("platform", PLATFORM.id);
        manifest.addProperty("configuration", "Release");
        manifest.addProperty("crt", PLATFORM.crt("Release"));
        manifest.addProperty("radrayDirty", false);
        manifest.addProperty("profilerEnabled", false);
        manifest.addProperty("buildId", "a".repeat(64));
        manifest.addProperty("radrayCommit", "b".repeat(40));
        manifest.addProperty("toolchain", "Clang");
        manifest.add("files", entries(List.of(PLATFORM.library)));
        manifest.add("companions", entries(List.of(PLATFORM.compiler)));
        manifest.add("licenses", entries(LICENSES));
        byte[] data = bytes(manifest);
        String id = NativeManifest.sha256(data);
        snapshot = Files.createDirectory(root.resolve(id));
        Files.write(snapshot.resolve("native-manifest.json"), data);
        Files.writeString(root.resolve("current.json"), "{\"schemaVersion\":1,\"contentId\":\"" + id + "\"}");
        for (String group : List.of("files", "companions", "licenses")) {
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
        NativeManifest.parse(data, NativeManifest.sha256(data), PLATFORM, true);
    }

    private NativeLibraryLocator locate() throws IOException {
        return NativeLibraryLocator.locate(PLATFORM, root.toString(), getClass().getClassLoader()).orElseThrow();
    }

    @Test
    void acceptsVerifiedStageAndLeavesItIntact() throws IOException {
        try (NativeLibraryLocator payload = locate()) {
            assertEquals(snapshot.resolve(PLATFORM.library).toRealPath(), payload.library());
        }
        assertTrue(Files.exists(snapshot.resolve(PLATFORM.compiler)));
    }

    @Test
    void rejectsEqualLengthTamperingBeforeLoading() throws IOException {
        for (String path : List.of(PLATFORM.library, PLATFORM.compiler, LICENSES.getLast())) {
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
                "licenses/other\\bad", "licenses/RADRAY/LICENSE")) {
            JsonObject invalid = manifest.deepCopy();
            invalid.getAsJsonArray("licenses").add(entries(List.of(path)).get(0));
            assertThrows(IllegalArgumentException.class, () -> parse(invalid));
        }
    }

    @Test
    void rejectsAbiDriftAndUnsafeDistribution() {
        for (String key : List.of("abiVersion", "abiInfoSize", "schemaVersion")) {
            JsonObject invalid = manifest.deepCopy();
            invalid.addProperty(key, 2);
            assertThrows(IllegalArgumentException.class, () -> parse(invalid));
        }
        for (String key : List.of("profilerEnabled", "radrayDirty")) {
            JsonObject invalid = manifest.deepCopy();
            invalid.addProperty(key, true);
            assertThrows(IllegalArgumentException.class, () -> parse(invalid));
        }
        manifest.getAsJsonArray("licenses").remove(0);
        assertThrows(IllegalArgumentException.class, () -> parse(manifest));
    }

    @Test
    void extractsOnlyVerifiedPackagedLibrariesAndRemovesTemporaryFiles() throws IOException {
        try (URLClassLoader loader = new URLClassLoader(new URL[]{root.toUri().toURL()}, null)) {
            assertTrue(NativeLibraryLocator.locate(PLATFORM, null, loader).isEmpty());
            String prefix = "natives/" + PLATFORM.id + "/";
            String name = prefix + "native-manifest.json";
            Files.createDirectories(root.resolve(prefix));
            for (String path : List.of(PLATFORM.library, PLATFORM.compiler, "native-manifest.json")) {
                Files.copy(snapshot.resolve(path), root.resolve(prefix + path));
            }
            Files.createDirectories(root.resolve("META-INF/licenses"));
            Files.move(snapshot.resolve("licenses"), root.resolve("META-INF/licenses/luciora-native"));
            JsonObject hashes = new JsonObject();
            hashes.addProperty(name, NativeManifest.sha256(bytes(manifest)));
            Files.write(root.resolve("META-INF/luciora-native-hashes.json"), bytes(hashes));
            Path extracted;
            try (var payload = NativeLibraryLocator.locate(PLATFORM, "", loader).orElseThrow()) {
                extracted = payload.library();
                assertArrayEquals(Files.readAllBytes(snapshot.resolve(PLATFORM.library)), Files.readAllBytes(extracted));
                assertTrue(Files.isRegularFile(payload.compiler()));
            }
            assertFalse(Files.exists(extracted.getParent()));
            Files.writeString(root.resolve(prefix + PLATFORM.compiler), "x".repeat(PLATFORM.compiler.length()));
            assertThrows(IOException.class, () -> NativeLibraryLocator.locate(PLATFORM, null, loader));
        }
    }
}
