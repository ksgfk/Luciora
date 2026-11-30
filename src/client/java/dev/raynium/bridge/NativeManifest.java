package dev.raynium.bridge;

import com.google.gson.JsonArray;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import java.nio.charset.StandardCharsets;
import java.util.List;

public record NativeManifest(int abiVersion, int abiInfoSize, String buildId, String radrayCommit,
                             boolean radrayDirty, String configuration, String platform,
                             String toolchain, String crt, FileEntry library, FileEntry compiler) {
    public static final int ABI_VERSION = 32;
    public record FileEntry(String path, long size, String sha256) {}

    List<FileEntry> payloadFiles() {
        return List.of(library, compiler);
    }

    public static NativeManifest parse(byte[] bytes) {
        JsonObject object = JsonParser.parseString(new String(bytes, StandardCharsets.UTF_8)).getAsJsonObject();
        if (object.get("schemaVersion").getAsInt() != 2 || object.get("abiVersion").getAsInt() != ABI_VERSION || object.get("abiInfoSize").getAsInt() != 240) {
            throw new IllegalArgumentException("Unsupported Raynium native manifest schema, ABI or CRT");
        }
        String platform = object.get("platform").getAsString();
        String configuration = object.get("configuration").getAsString();
        String crt = object.get("crt").getAsString();
        String buildId = object.get("buildId").getAsString();
        String commit = object.get("radrayCommit").getAsString();
        String toolchain = object.get("toolchain").getAsString();
        if (!platform.equals(NativeLibraryLocator.WINDOWS_X64) || !(configuration.equals("Debug") || configuration.equals("Release")) || !crt.equals(configuration.equals("Debug") ? "MTd" : "MT") || !buildId.matches("[0-9a-f]{64}") || !commit.matches("[0-9a-f]{40}") || toolchain.isBlank() || !object.get("radrayDirty").getAsJsonPrimitive().isBoolean()) {
            throw new IllegalArgumentException("Invalid Raynium native build identity");
        }
        return new NativeManifest(ABI_VERSION, 240, buildId, commit, object.get("radrayDirty").getAsBoolean(),
                                  configuration, platform, toolchain, crt,
                                  readFile(object, "files", "rayniumruntime.dll"),
                                  readFile(object, "companions", "dxcompiler.dll"));
    }

    private static FileEntry readFile(JsonObject object, String listName, String expectedName) {
        JsonArray files = object.getAsJsonArray(listName);
        if (files == null || files.size() != 1)
            throw new IllegalArgumentException("Unsupported native payload list: " + listName);
        JsonObject file = files.get(0).getAsJsonObject();
        FileEntry library = new FileEntry(file.get("path").getAsString(), file.get("size").getAsLong(),
                                          file.get("sha256").getAsString());
        if (!library.path().equals(expectedName) || library.size() <= 0 || library.size() > 1024L * 1024 * 1024 || !library.sha256().matches("[0-9a-f]{64}")) {
            throw new IllegalArgumentException("Invalid Raynium native DLL entry");
        }
        return library;
    }
}
