package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.google.gson.JsonArray;
import com.google.gson.JsonObject;
import java.nio.charset.StandardCharsets;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.ValueSource;

class NativeManifestTest {
    private JsonObject manifest(String configuration) {
        JsonObject object = new JsonObject();
        object.addProperty("schemaVersion", 3);
        object.addProperty("abiVersion", NativeManifest.ABI_VERSION);
        object.addProperty("abiInfoSize", 240);
        object.addProperty("platform", "windows-x86_64");
        object.addProperty("configuration", configuration);
        object.addProperty("crt", configuration.equals("Debug") ? "MDd" : "MD");
        object.addProperty("buildId", "a".repeat(64));
        object.addProperty("radrayCommit", "b".repeat(40));
        object.addProperty("radrayDirty", false);
        object.addProperty("toolchain", "MSVC-test");
        object.add("files", new JsonArray(1));
        object.add("companions", new JsonArray(1));
        object.getAsJsonArray("files").add(file("lucioraruntime.dll"));
        object.getAsJsonArray("companions").add(file("dxcompiler.dll"));
        return object;
    }

    private static JsonObject file(String name) {
        JsonObject entry = new JsonObject();
        entry.addProperty("path", name);
        entry.addProperty("size", 1);
        entry.addProperty("sha256", "c".repeat(64));
        return entry;
    }

    private NativeManifest parse(JsonObject object) {
        return NativeManifest.parse(object.toString().getBytes(StandardCharsets.UTF_8));
    }

    @ParameterizedTest
    @ValueSource(strings = {"Debug", "Release"})
    void parsesLinuxMetadataIndependentlyOfHost(String config) {
        var object = manifest(config);
        object.addProperty("platform", "linux-x86_64");
        object.addProperty("crt", "gnu");
        object.getAsJsonArray("files").get(0).getAsJsonObject().addProperty("path", "liblucioraruntime.so");
        var companions = object.getAsJsonArray("companions");
        companions.set(0, file("radray_shader_worker"));
        companions.add(file("libdxcompiler.so"));
        var parsed = parse(object);
        assertEquals("linux-x86_64", parsed.platform());
        assertEquals("radray_shader_worker", parsed.worker().orElseThrow().path());
        assertEquals("libdxcompiler.so", parsed.compiler().path());
        var missingWorker = object.deepCopy();
        missingWorker.getAsJsonArray("companions").remove(0);
        assertThrows(IllegalArgumentException.class, () -> parse(missingWorker));
        object.addProperty("crt", "MT");
        assertThrows(IllegalArgumentException.class, () -> parse(object));
    }

    @ParameterizedTest
    @ValueSource(strings = {"Debug", "Release"})
    void acceptsMatchingCrtAndCompletePayload(String configuration) {
        var parsed = parse(manifest(configuration));
        assertEquals("lucioraruntime.dll", parsed.library().path());
        assertEquals("dxcompiler.dll", parsed.compiler().path());
        assertTrue(parsed.worker().isEmpty());
        assertEquals(configuration.equals("Debug") ? "MDd" : "MD", parsed.crt());
    }

    @ParameterizedTest
    @ValueSource(strings = {"schema", "old-abi", "MT", "MDd", "MTd", "debug-mt", "missing", "extra", "path", "hash", "missing-compiler", "compiler-path", "extra-worker"})
    void rejectsIncompatibleOrUnsafePayload(String mutation) {
        var object = manifest("Release");
        var files = object.getAsJsonArray("files");
        switch (mutation) {
            case "old-abi" -> object.addProperty("abiVersion", 18);
            case "schema" -> object.addProperty("schemaVersion", 1);
            case "missing-compiler" -> object.remove("companions");
            case "compiler-path" -> object.getAsJsonArray("companions").set(0, file("../dxcompiler.dll"));
            case "extra-worker" -> {
                var companions = object.getAsJsonArray("companions");
                companions.set(0, file("radray_shader_worker.exe"));
                companions.add(file("dxcompiler.dll"));
            }
            case "MT", "MDd", "MTd" -> object.addProperty("crt", mutation);
            case "debug-mt" -> object.addProperty("configuration", "Debug");
            case "missing" -> files.remove(0);
            case "path" -> files.get(0).getAsJsonObject().addProperty("path", "../lucioraruntime.dll");
            case "extra" -> files.add(files.get(0).deepCopy());
            case "hash" -> files.get(0).getAsJsonObject().addProperty("sha256", "invalid");
            default -> throw new AssertionError(mutation);
        }
        assertThrows(IllegalArgumentException.class, () -> parse(object));
    }
}
