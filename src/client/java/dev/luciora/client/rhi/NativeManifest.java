package dev.luciora.client.rhi;

import dev.luciora.bridge.NativePlatform;
import com.google.gson.JsonArray;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import java.nio.charset.StandardCharsets;
import java.util.List;
import java.util.ArrayList;

public record NativeManifest(int abiVersion, int abiInfoSize, String buildId, String radrayCommit,
                             boolean radrayDirty, String configuration, String platform,
                             String toolchain, String crt, FileEntry library, String luisaCommit, List<FileEntry> companions) {
    public static final int ABI_VERSION = 78;
    public record FileEntry(String path, long size, String sha256) {}

    List<FileEntry> payloadFiles() {
        var files = new ArrayList<>(companions);
        files.add(library);
        return List.copyOf(files);
    }

    public static NativeManifest parse(byte[] bytes) {
        JsonObject object = JsonParser.parseString(new String(bytes, StandardCharsets.UTF_8)).getAsJsonObject();
        if (object.get("schemaVersion").getAsInt() != 3 || object.get("abiVersion").getAsInt() != ABI_VERSION || object.get("abiInfoSize").getAsInt() != 248) {
            throw new IllegalArgumentException("Unsupported Luciora native manifest schema, ABI or CRT");
        }
        String platform = object.get("platform").getAsString();
        NativePlatform target = NativePlatform.fromId(platform);
        String configuration = object.get("configuration").getAsString();
        String crt = object.get("crt").getAsString();
        String buildId = object.get("buildId").getAsString();
        String commit = object.get("radrayCommit").getAsString();
        String toolchain = object.get("toolchain").getAsString();
        if (!target.validCrt(configuration, crt) || !buildId.matches("[0-9a-f]{64}") || !commit.matches("[0-9a-f]{40}") || toolchain.isBlank() || !object.get("radrayDirty").getAsJsonPrimitive().isBoolean()) {
            throw new IllegalArgumentException("Invalid Luciora native build identity");
        }
        String luisa = object.get("luisaCommit").getAsString();
        if (!luisa.matches("[0-9a-f]{40}"))
            throw new IllegalArgumentException("Invalid Luisa compiler revision");
        var names = target.compilerLibraries();
        var companions = new ArrayList<FileEntry>();
        for (int i = 0; i < names.size(); i++)
            companions.add(readFile(object, "companions", i, names.size(), names.get(i)));
        return new NativeManifest(ABI_VERSION, 248, buildId, commit, object.get("radrayDirty").getAsBoolean(),
                                  configuration, platform, toolchain, crt,
                                  readFile(object, "files", 0, 1, target.runtimeLibrary()),
                                  luisa, List.copyOf(companions));
    }

    private static FileEntry readFile(JsonObject object, String listName, int index, int count, String expectedName) {
        JsonArray files = object.getAsJsonArray(listName);
        if (files == null || files.size() != count)
            throw new IllegalArgumentException("Unsupported native payload list: " + listName);
        JsonObject file = files.get(index).getAsJsonObject();
        FileEntry library = new FileEntry(file.get("path").getAsString(), file.get("size").getAsLong(),
                                          file.get("sha256").getAsString());
        if (!library.path().equals(expectedName) || library.size() <= 0 || library.size() > 1024L * 1024 * 1024 || !library.sha256().matches("[0-9a-f]{64}")) {
            throw new IllegalArgumentException("Invalid Luciora native library entry");
        }
        return library;
    }
}
