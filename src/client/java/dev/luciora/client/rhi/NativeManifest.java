package dev.luciora.client.rhi;

import com.google.gson.JsonObject;
import dev.luciora.bridge.NativePlatform;

import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

public record NativeManifest(int abiVersion, int abiInfoSize, String buildId, String radrayCommit, boolean radrayDirty,
                             String configuration, String platform, String toolchain, String crt, FileEntry library,
                             String luisaCommit, List<FileEntry> companions) {
    public static final int ABI_VERSION = 80;
    public static final int ABI_INFO_SIZE = 248;
    private static final Set<String> RUNTIME_FIELDS = Set.of("schemaVersion", "platform", "abiVersion", "abiInfoSize", "buildId", "radrayCommit", "luisaCommit", "radrayDirty", "configuration", "crt", "profilerEnabled", "toolchain", "files", "companions");

    public record FileEntry(String path, long size, String sha256) {
        dev.luciora.bridge.NativeManifest.Entry toBridgeEntry() {
            return new dev.luciora.bridge.NativeManifest.Entry(path, size, sha256);
        }

        static FileEntry fromBridgeEntry(dev.luciora.bridge.NativeManifest.Entry entry) {
            return new FileEntry(entry.path(), entry.size(), entry.sha256());
        }
    }

    List<FileEntry> payloadFiles() {
        var files = new ArrayList<>(companions);
        files.add(library);
        return List.copyOf(files);
    }

    List<dev.luciora.bridge.NativeManifest.Entry> bridgePayloadFiles() {
        var files = new ArrayList<dev.luciora.bridge.NativeManifest.Entry>(companions.size() + 1);
        for (var entry : companions) {
            files.add(entry.toBridgeEntry());
        }
        files.add(library.toBridgeEntry());
        return List.copyOf(files);
    }

    public static NativeManifest parse(byte[] bytes) {
        return parse(dev.luciora.bridge.NativeManifest.parseObject(bytes));
    }

    static NativeManifest parse(JsonObject object) {
        dev.luciora.bridge.NativeManifest.requireAllowedKeys(object, RUNTIME_FIELDS);
        dev.luciora.bridge.NativeManifest.require(dev.luciora.bridge.NativeManifest.requireNumber(object, "schemaVersion") == 3 && dev.luciora.bridge.NativeManifest.requireNumber(object, "abiVersion") == ABI_VERSION && dev.luciora.bridge.NativeManifest.requireNumber(object, "abiInfoSize") == ABI_INFO_SIZE, "runtime schema or ABI");
        String platform = dev.luciora.bridge.NativeManifest.requireString(object, "platform");
        NativePlatform target = NativePlatform.fromId(platform);
        String configuration = dev.luciora.bridge.NativeManifest.requireString(object, "configuration");
        String crt = dev.luciora.bridge.NativeManifest.requireString(object, "crt");
        String buildId = dev.luciora.bridge.NativeManifest.requireHash(dev.luciora.bridge.NativeManifest.requireString(object, "buildId"), "buildId");
        String commit = dev.luciora.bridge.NativeManifest.requireCommit(dev.luciora.bridge.NativeManifest.requireString(object, "radrayCommit"), "radrayCommit");
        String luisa = dev.luciora.bridge.NativeManifest.requireCommit(dev.luciora.bridge.NativeManifest.requireString(object, "luisaCommit"), "luisaCommit");
        String toolchain = dev.luciora.bridge.NativeManifest.requireString(object, "toolchain");
        boolean dirty = dev.luciora.bridge.NativeManifest.requireBoolean(object, "radrayDirty");
        dev.luciora.bridge.NativeManifest.requireBoolean(object, "profilerEnabled");
        dev.luciora.bridge.NativeManifest.require(target.validCrt(configuration, crt) && !toolchain.isBlank(), "runtime build identity");

        Set<String> seen = new HashSet<>();
        var files = dev.luciora.bridge.NativeManifest.parseEntries(object, "files", seen);
        var rawCompanions = dev.luciora.bridge.NativeManifest.parseEntries(object, "companions", seen);
        dev.luciora.bridge.NativeManifest.require(files.size() == 1 && files.getFirst().path().equals(target.runtimeLibrary()), "runtime library");
        var expectedNames = target.compilerLibraries();
        dev.luciora.bridge.NativeManifest.require(rawCompanions.size() == expectedNames.size(), "runtime companions");
        var companions = new ArrayList<FileEntry>(rawCompanions.size());
        for (int i = 0; i < expectedNames.size(); i++) {
            var entry = rawCompanions.get(i);
            dev.luciora.bridge.NativeManifest.require(entry.path().equals(expectedNames.get(i)), "runtime companion " + i);
            companions.add(FileEntry.fromBridgeEntry(entry));
        }
        return new NativeManifest(ABI_VERSION, ABI_INFO_SIZE, buildId, commit, dirty, configuration, platform, toolchain, crt, FileEntry.fromBridgeEntry(files.getFirst()), luisa, List.copyOf(companions));
    }
}
