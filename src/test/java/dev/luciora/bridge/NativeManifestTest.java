package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.google.gson.JsonArray;
import com.google.gson.JsonObject;

import java.io.IOException;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;

import org.junit.jupiter.api.BeforeEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

final class NativeManifestTest {
    private static final NativePlatform PLATFORM = NativePlatform.current();

    @TempDir
    Path root;
    private Path stage;
    private JsonObject sceneManifest;
    private Path sceneSnapshot;

    @BeforeEach
    void stageFixture() throws IOException {
        stage = Files.createDirectory(root.resolve("stage"));
        sceneManifest = buildManifest("Release", false, false);
        sceneSnapshot = writeSnapshot(stage, sceneManifest);
    }

    private static JsonObject entry(String path) {
        byte[] data = path.getBytes(StandardCharsets.UTF_8);
        JsonObject object = new JsonObject();
        object.addProperty("path", path);
        object.addProperty("size", data.length);
        object.addProperty("sha256", NativeManifest.sha256(data));
        return object;
    }

    private static JsonArray entries(List<String> paths) {
        JsonArray array = new JsonArray();
        for (String path : paths) {
            array.add(entry(path));
        }
        return array;
    }

    private static JsonObject buildManifest(String configuration, boolean profiler, boolean withRuntime) {
        JsonObject root = new JsonObject();
        root.addProperty("schemaVersion", NativeManifest.SCHEMA_VERSION);
        root.addProperty("platform", PLATFORM.id);
        root.addProperty("configuration", configuration);
        root.addProperty("crt", PLATFORM.crt(configuration));
        root.addProperty("toolchain", "Clang-22.1.3");
        root.addProperty("profilerEnabled", profiler);
        List<String> licensePaths = withRuntime ? List.of("licenses/LICENSE", "licenses/rhi/RadRay.txt") : List.of("licenses/LICENSE");
        root.add("licenses", entries(licensePaths));

        JsonObject components = new JsonObject();
        JsonObject scene = new JsonObject();
        scene.addProperty("abiVersion", NativeManifest.SCENE_ABI_VERSION);
        scene.addProperty("abiInfoSize", NativeManifest.SCENE_ABI_INFO_SIZE);
        scene.addProperty("buildId", "a".repeat(64));
        scene.add("library", entry(PLATFORM.library));
        scene.add("companions", new JsonArray());
        scene.add("systemDependencies", new JsonArray());
        components.add("scene", scene);

        if (withRuntime) {
            JsonObject runtime = new JsonObject();
            runtime.addProperty("abiVersion", NativeManifest.GPU_ABI_VERSION);
            runtime.addProperty("abiInfoSize", NativeManifest.GPU_ABI_INFO_SIZE);
            runtime.addProperty("buildId", "c".repeat(64));
            runtime.add("library", entry(PLATFORM.runtimeLibrary));
            String coreCompanion = "luisa-core" + PLATFORM.sharedSuffix;
            runtime.add("companions", entries(List.of(coreCompanion, PLATFORM.luisaAdapterLibrary)));
            runtime.add("systemDependencies", new JsonArray());
            JsonObject deps = new JsonObject();
            JsonObject radray = new JsonObject();
            radray.addProperty("commit", "b".repeat(40));
            radray.addProperty("dirty", false);
            deps.add("radray", radray);
            JsonObject luisa = new JsonObject();
            luisa.addProperty("commit", "d".repeat(40));
            deps.add("luisa", luisa);
            runtime.add("dependencies", deps);
            components.add("runtime", runtime);
        }
        root.add("components", components);
        return root;
    }

    private static Path writeSnapshot(Path stageRoot, JsonObject manifest) throws IOException {
        byte[] data = bytes(manifest);
        String id = NativeManifest.sha256(data);
        Path snapshot = Files.createDirectory(stageRoot.resolve(id));
        Files.write(snapshot.resolve(NativeLibraryLocator.MANIFEST), data);
        Files.writeString(stageRoot.resolve("current.json"), "{\"schemaVersion\":1,\"contentId\":\"" + id + "\"}");
        for (var element : manifest.getAsJsonArray("licenses")) {
            writePayloadFile(snapshot, element.getAsJsonObject().get("path").getAsString());
        }
        JsonObject components = manifest.getAsJsonObject("components");
        for (String name : components.keySet()) {
            JsonObject component = components.getAsJsonObject(name);
            writePayloadFile(snapshot, component.getAsJsonObject("library").get("path").getAsString());
            for (var companion : component.getAsJsonArray("companions")) {
                writePayloadFile(snapshot, companion.getAsJsonObject().get("path").getAsString());
            }
        }
        return snapshot;
    }

    private static void writePayloadFile(Path directory, String relative) throws IOException {
        Path target = directory.resolve(relative);
        Files.createDirectories(target.getParent());
        Files.writeString(target, relative);
    }

    private static byte[] bytes(JsonObject object) {
        return object.toString().getBytes(StandardCharsets.UTF_8);
    }

    private static void parse(JsonObject object, boolean requireDistribution) {
        byte[] data = bytes(object);
        NativeManifest.parse(data, NativeManifest.sha256(data), PLATFORM, requireDistribution);
    }

    private NativeLibraryLocator.Payload locateScene() throws IOException {
        return NativeLibraryLocator.locateScene(PLATFORM, stage.toString(), null, getClass().getClassLoader()).orElseThrow();
    }

    @Test
    void acceptsVerifiedSceneAndRuntimeStagesInPlace() throws IOException {
        try (var payload = locateScene()) {
            assertEquals(sceneSnapshot.resolve(PLATFORM.library).toRealPath(), payload.library());
            assertTrue(payload.companions().isEmpty());
            assertFalse(payload.temporary());
        }
        assertTrue(Files.exists(sceneSnapshot.resolve(PLATFORM.library)));
        assertTrue(NativeLibraryLocator.locateRuntime(PLATFORM, stage.toString(), null, getClass().getClassLoader()).isEmpty());
        assertFalse(NativeLibraryLocator.checkRuntime(PLATFORM, stage.toString(), getClass().getClassLoader()).available());

        Path fullStage = Files.createDirectory(root.resolve("full-stage"));
        JsonObject fullManifest = buildManifest("Release", false, true);
        Path fullSnapshot = writeSnapshot(fullStage, fullManifest);
        assertTrue(NativeLibraryLocator.checkRuntime(PLATFORM, fullStage.toString(), getClass().getClassLoader()).available());
        try (var payload = NativeLibraryLocator.locateRuntime(PLATFORM, fullStage.toString(), null, getClass().getClassLoader()).orElseThrow()) {
            assertEquals(fullSnapshot.resolve(PLATFORM.runtimeLibrary).toRealPath(), payload.library());
            assertEquals(2, payload.companions().size());
            assertEquals(PLATFORM.luisaAdapterLibrary, payload.companions().getLast().getFileName().toString());
            assertFalse(payload.temporary());
        }
    }

    @Test
    void rejectsEqualLengthTamperingBeforeLoading() throws IOException {
        for (String path : List.of(PLATFORM.library, "licenses/LICENSE")) {
            Path target = sceneSnapshot.resolve(path);
            Files.writeString(target, "x".repeat(path.length()));
            assertThrows(IOException.class, this::locateScene);
            Files.writeString(target, path);
        }
    }

    @Test
    void checksPointerIdentityAndPaths() throws IOException {
        Files.writeString(sceneSnapshot.resolve(NativeLibraryLocator.MANIFEST), sceneManifest + " ");
        assertThrows(IllegalArgumentException.class, this::locateScene);
        Files.writeString(stage.resolve("current.json"), "{\"schemaVersion\":1,\"contentId\":\"../bad\"}");
        assertThrows(IllegalArgumentException.class, this::locateScene);
        for (String path : List.of("../bad", "licenses/../bad", "licenses/./bad", "licenses/absolute:bad", "licenses/other\\bad", "licenses/license")) {
            JsonObject invalid = sceneManifest.deepCopy();
            invalid.getAsJsonArray("licenses").add(entry(path));
            assertThrows(IllegalArgumentException.class, () -> parse(invalid, false));
        }
    }

    @Test
    void rejectsAbiDriftAndUnsafeDistribution() {
        JsonObject badSchema = sceneManifest.deepCopy();
        badSchema.addProperty("schemaVersion", 5);
        assertThrows(IllegalArgumentException.class, () -> parse(badSchema, false));

        JsonObject badSceneAbi = sceneManifest.deepCopy();
        badSceneAbi.getAsJsonObject("components").getAsJsonObject("scene").addProperty("abiVersion", 8);
        assertThrows(IllegalArgumentException.class, () -> parse(badSceneAbi, false));

        JsonObject instrumented = buildManifest("Release", true, false);
        assertThrows(IllegalArgumentException.class, () -> parse(instrumented, true));

        JsonObject extra = sceneManifest.deepCopy();
        extra.add("unexpected", new JsonArray());
        assertThrows(IllegalArgumentException.class, () -> parse(extra, false));

        JsonObject full = buildManifest("Release", false, true);
        parse(full, true);

        JsonObject dirtyRadray = full.deepCopy();
        dirtyRadray.getAsJsonObject("components").getAsJsonObject("runtime").getAsJsonObject("dependencies").getAsJsonObject("radray").addProperty("dirty", true);
        assertThrows(IllegalArgumentException.class, () -> parse(dirtyRadray, true));

        JsonObject badOrder = full.deepCopy();
        JsonArray companions = badOrder.getAsJsonObject("components").getAsJsonObject("runtime").getAsJsonArray("companions");
        var first = companions.get(0);
        var last = companions.get(1);
        JsonArray swapped = new JsonArray();
        swapped.add(last);
        swapped.add(first);
        badOrder.getAsJsonObject("components").getAsJsonObject("runtime").add("companions", swapped);
        assertThrows(IllegalArgumentException.class, () -> parse(badOrder, false));

        JsonObject noRhiLicense = full.deepCopy();
        noRhiLicense.add("licenses", entries(List.of("licenses/LICENSE")));
        assertThrows(IllegalArgumentException.class, () -> parse(noRhiLicense, false));

        JsonObject noLicenses = sceneManifest.deepCopy();
        noLicenses.getAsJsonArray("licenses").remove(0);
        assertThrows(IllegalArgumentException.class, () -> parse(noLicenses, false));
    }

    @Test
    void extractsPackagedPayloadsToTempOrContentAddressedCache() throws IOException {
        Path jarRoot = Files.createDirectory(root.resolve("jar"));
        try (URLClassLoader loader = new URLClassLoader(new URL[]{jarRoot.toUri().toURL()}, null)) {
            assertTrue(NativeLibraryLocator.locateScene(PLATFORM, null, null, loader).isEmpty());
            JsonObject full = buildManifest("Release", false, true);
            byte[] manifestBytes = bytes(full);
            String prefix = "natives/" + PLATFORM.id + "/";
            String manifestName = prefix + NativeLibraryLocator.MANIFEST;
            Files.createDirectories(jarRoot.resolve(prefix));
            Files.write(jarRoot.resolve(manifestName), manifestBytes);
            JsonObject hashes = new JsonObject();
            hashes.addProperty(manifestName, NativeManifest.sha256(manifestBytes));

            for (var element : full.getAsJsonArray("licenses")) {
                String path = element.getAsJsonObject().get("path").getAsString();
                String resource = "META-INF/licenses/luciora-native/" + path.substring("licenses/".length());
                Path file = jarRoot.resolve(resource);
                Files.createDirectories(file.getParent());
                Files.writeString(file, path);
                if (path.startsWith("licenses/rhi/")) {
                    hashes.addProperty(resource, element.getAsJsonObject().get("sha256").getAsString());
                }
            }
            for (String name : List.of("scene", "runtime")) {
                JsonObject component = full.getAsJsonObject("components").getAsJsonObject(name);
                writePayloadFile(jarRoot.resolve(prefix), component.getAsJsonObject("library").get("path").getAsString());
                for (var companion : component.getAsJsonArray("companions")) {
                    writePayloadFile(jarRoot.resolve(prefix), companion.getAsJsonObject().get("path").getAsString());
                }
            }
            Files.write(jarRoot.resolve(NativeLibraryLocator.HASHES), bytes(hashes));

            Path tempExtracted;
            try (var payload = NativeLibraryLocator.locateScene(PLATFORM, "", null, loader).orElseThrow()) {
                assertTrue(payload.temporary());
                tempExtracted = payload.library();
                assertArrayEquals(PLATFORM.library.getBytes(StandardCharsets.UTF_8), Files.readAllBytes(tempExtracted));
            }
            assertFalse(Files.exists(tempExtracted.getParent()));

            Path gameDir = Files.createDirectory(root.resolve("game"));
            Path cachedScene;
            Path cachedRuntime;
            try (var scenePayload = NativeLibraryLocator.locateScene(PLATFORM, null, gameDir, loader).orElseThrow()) {
                assertFalse(scenePayload.temporary());
                cachedScene = scenePayload.library();
                assertTrue(cachedScene.startsWith(gameDir.resolve(".luciora/natives").resolve(PLATFORM.id).toAbsolutePath().normalize()));
            }
            try (var runtimePayload = NativeLibraryLocator.locateRuntime(PLATFORM, null, gameDir, loader).orElseThrow()) {
                assertFalse(runtimePayload.temporary());
                cachedRuntime = runtimePayload.library();
                assertEquals(cachedScene.getParent(), cachedRuntime.getParent());
                assertEquals(2, runtimePayload.companions().size());
            }
            assertTrue(Files.exists(cachedScene));
            assertTrue(Files.exists(cachedRuntime));

            Path cachedCompanion = cachedRuntime.getParent().resolve("luisa-core" + PLATFORM.sharedSuffix);
            String original = Files.readString(cachedCompanion);
            Files.writeString(cachedCompanion, "X".repeat(original.length()));
            assertThrows(IOException.class, () -> NativeLibraryLocator.locateRuntime(PLATFORM, null, gameDir, loader));

            Files.writeString(jarRoot.resolve(prefix + PLATFORM.library), "x".repeat(PLATFORM.library.length()));
            assertThrows(IOException.class, () -> NativeLibraryLocator.locateScene(PLATFORM, null, null, loader));
        }
    }
}
