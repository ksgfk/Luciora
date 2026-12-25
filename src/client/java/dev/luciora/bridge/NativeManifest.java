package dev.luciora.bridge;

import com.google.gson.Gson;
import com.google.gson.GsonBuilder;
import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.Strictness;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.DigestInputStream;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.HexFormat;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.regex.Pattern;

public record NativeManifest(NativePlatform platform, String configuration, String crt, String toolchain,
                             boolean profilerEnabled, List<Entry> licenses, Component scene, Component runtime) {
    public static final int SCHEMA_VERSION = 6;
    public static final int SCENE_ABI_VERSION = 12;
    public static final int SCENE_ABI_INFO_SIZE = 76;
    public static final int GPU_ABI_VERSION = 80;
    public static final int GPU_ABI_INFO_SIZE = 248;

    private static final Gson JSON = new GsonBuilder().setStrictness(Strictness.STRICT).create();
    private static final Pattern HASH = Pattern.compile("[0-9a-f]{64}");
    private static final Pattern COMMIT = Pattern.compile("[0-9a-f]{40}");
    private static final Pattern FILE = Pattern.compile("[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)*");
    private static final Pattern RHI_LICENSE = Pattern.compile("licenses/rhi/[A-Za-z0-9_.-]+\\.txt");
    private static final Set<String> TOP_FIELDS = Set.of("schemaVersion", "platform", "configuration", "crt", "toolchain", "profilerEnabled", "licenses", "components");
    private static final Set<String> SCENE_FIELDS = Set.of("abiVersion", "abiInfoSize", "buildId", "library", "companions", "systemDependencies");
    private static final Set<String> RUNTIME_FIELDS = Set.of("abiVersion", "abiInfoSize", "buildId", "library", "companions", "systemDependencies", "dependencies");

    public record Entry(String path, long size, String sha256) {
        public void verify(InputStream input) throws IOException {
            MessageDigest digest = newDigest();
            long bytes = new DigestInputStream(input, digest).transferTo(OutputStream.nullOutputStream());
            if (bytes != size || !HexFormat.of().formatHex(digest.digest()).equals(sha256)) {
                throw new IOException("Native payload mismatch for " + path);
            }
        }
    }

    public record DependencyPin(String commit, boolean dirty) {}

    public record RuntimeDependencies(DependencyPin radray, String luisaCommit) {}

    public record Component(int abiVersion, int abiInfoSize, String buildId, Entry library,
                            List<Entry> companions, List<String> systemDependencies,
                            RuntimeDependencies dependencies) {
        public List<Entry> payloadFiles() {
            List<Entry> files = new ArrayList<>(companions.size() + 1);
            files.addAll(companions);
            files.add(library);
            return List.copyOf(files);
        }
    }

    public boolean hasRuntime() {
        return runtime != null;
    }

    public List<Entry> allBinaryEntries() {
        List<Entry> files = new ArrayList<>(scene.payloadFiles());
        if (runtime != null) {
            files.addAll(runtime.payloadFiles());
        }
        return List.copyOf(files);
    }

    public static String contentId(byte[] pointer) {
        JsonObject json = parseObject(pointer);
        String id = requireString(json, "contentId");
        require(requireNumber(json, "schemaVersion") == 1 && HASH.matcher(id).matches(), "current.json");
        return id;
    }

    public static String packagedHash(byte[] index, String path) {
        String hash = requireString(parseObject(index), path);
        require(HASH.matcher(hash).matches(), path);
        return hash;
    }

    public static JsonObject packagedHashes(byte[] index) {
        JsonObject json = parseObject(index);
        for (var entry : json.entrySet()) {
            require(entry.getValue().isJsonPrimitive() && entry.getValue().getAsJsonPrimitive().isString(), entry.getKey());
            requireHash(entry.getValue().getAsString(), entry.getKey());
        }
        return json;
    }

    public static NativeManifest parse(byte[] bytes, String expectedHash, NativePlatform platform, boolean requireDistribution) {
        require(sha256(bytes).equals(expectedHash), "manifest SHA-256");
        JsonObject json = parseObject(bytes);
        requireAllowedKeys(json, TOP_FIELDS);
        require(requireNumber(json, "schemaVersion") == SCHEMA_VERSION, "schemaVersion");
        String platformId = requireString(json, "platform");
        require(platformId.equals(platform.id), "platform");
        String configuration = requireString(json, "configuration");
        require((configuration.equals("Debug") || configuration.equals("Release")) && requireString(json, "crt").equals(platform.crt(configuration)), "configuration or CRT");
        String toolchain = requireString(json, "toolchain");
        require(!toolchain.isBlank(), "toolchain");
        boolean profiler = requireBoolean(json, "profilerEnabled");
        require(!requireDistribution || (configuration.equals("Release") && !profiler), "distribution build");

        Set<String> seen = new HashSet<>();
        List<Entry> licenses = parseEntries(json, "licenses", seen);
        require(!licenses.isEmpty() && licenses.stream().anyMatch(entry -> entry.path.equals("licenses/LICENSE")), "licenses");

        require(json.has("components") && json.get("components").isJsonObject(), "components");
        JsonObject components = json.getAsJsonObject("components");
        require(components.has("scene") && components.get("scene").isJsonObject(), "components.scene");
        requireAllowedKeys(components, Set.of("scene", "runtime"));

        Component scene = parseScene(components.getAsJsonObject("scene"), platform, seen);
        Component runtime = null;
        if (components.has("runtime")) {
            require(components.get("runtime").isJsonObject(), "components.runtime");
            runtime = parseRuntime(components.getAsJsonObject("runtime"), platform, seen, requireDistribution);
            require(licenses.stream().anyMatch(entry -> RHI_LICENSE.matcher(entry.path).matches()), "runtime licenses");
        }
        return new NativeManifest(platform, configuration, platform.crt(configuration), toolchain, profiler, licenses, scene, runtime);
    }

    private static Component parseScene(JsonObject json, NativePlatform platform, Set<String> seen) {
        requireAllowedKeys(json, SCENE_FIELDS);
        require(requireNumber(json, "abiVersion") == SCENE_ABI_VERSION && requireNumber(json, "abiInfoSize") == SCENE_ABI_INFO_SIZE, "scene ABI");
        String buildId = requireHash(requireString(json, "buildId"), "scene.buildId");
        Entry library = parseEntry(requireObject(json, "library"), "scene.library", seen);
        require(library.path.equals(platform.library), "scene library");
        List<Entry> companions = parseEntries(json, "companions", seen);
        require(companions.isEmpty(), "scene companions");
        List<String> systemDependencies = parseStringList(json, "systemDependencies");
        return new Component(SCENE_ABI_VERSION, SCENE_ABI_INFO_SIZE, buildId, library, companions, systemDependencies, null);
    }

    private static Component parseRuntime(JsonObject json, NativePlatform platform, Set<String> seen, boolean requireDistribution) {
        requireAllowedKeys(json, RUNTIME_FIELDS);
        require(requireNumber(json, "abiVersion") == GPU_ABI_VERSION && requireNumber(json, "abiInfoSize") == GPU_ABI_INFO_SIZE, "runtime ABI");
        String buildId = requireHash(requireString(json, "buildId"), "runtime.buildId");
        Entry library = parseEntry(requireObject(json, "library"), "runtime.library", seen);
        require(library.path.equals(platform.runtimeLibrary), "runtime library");
        List<Entry> companions = parseEntries(json, "companions", seen);
        require(!companions.isEmpty(), "runtime companions");
        for (Entry companion : companions) {
            require(!companion.path.contains("/") && companion.path.endsWith(platform.sharedSuffix), "runtime companion " + companion.path);
        }
        require(companions.getLast().path.equals(platform.luisaAdapterLibrary), "runtime adapter companion");
        List<String> systemDependencies = parseStringList(json, "systemDependencies");
        JsonObject deps = requireObject(json, "dependencies");
        requireAllowedKeys(deps, Set.of("radray", "luisa"));
        JsonObject radray = requireObject(deps, "radray");
        requireAllowedKeys(radray, Set.of("commit", "dirty"));
        String radrayCommit = requireCommit(requireString(radray, "commit"), "radray.commit");
        boolean radrayDirty = requireBoolean(radray, "dirty");
        require(!requireDistribution || !radrayDirty, "dirty radray build");
        JsonObject luisa = requireObject(deps, "luisa");
        requireAllowedKeys(luisa, Set.of("commit"));
        String luisaCommit = requireCommit(requireString(luisa, "commit"), "luisa.commit");
        return new Component(GPU_ABI_VERSION, GPU_ABI_INFO_SIZE, buildId, library, companions, systemDependencies,
                new RuntimeDependencies(new DependencyPin(radrayCommit, radrayDirty), luisaCommit));
    }

    private static Entry parseEntry(JsonObject file, String field, Set<String> seen) {
        requireAllowedKeys(file, Set.of("path", "size", "sha256"));
        String path = requireString(file, "path");
        long size = requireNumber(file, "size");
        String hash = requireHash(requireString(file, "sha256"), "file metadata " + path);
        require(FILE.matcher(path).matches() && !path.startsWith(".") && !path.contains("/.") && seen.add(path.toLowerCase(Locale.ROOT)), field + " " + path);
        require(size > 0 && size <= (1L << 30), field + " " + path);
        return new Entry(path, size, hash);
    }

    public static List<Entry> parseEntries(JsonObject json, String group, Set<String> seen) {
        require(json.has(group) && json.get(group).isJsonArray(), group);
        List<Entry> result = new ArrayList<>();
        for (JsonElement element : json.getAsJsonArray(group)) {
            require(element.isJsonObject(), group);
            result.add(parseEntry(element.getAsJsonObject(), group, seen));
        }
        return List.copyOf(result);
    }

    private static List<String> parseStringList(JsonObject json, String group) {
        require(json.has(group) && json.get(group).isJsonArray(), group);
        List<String> result = new ArrayList<>();
        for (JsonElement element : json.getAsJsonArray(group)) {
            require(element.isJsonPrimitive() && element.getAsJsonPrimitive().isString(), group);
            String value = element.getAsString();
            require(!value.isBlank(), group);
            result.add(value);
        }
        return List.copyOf(result);
    }

    private static JsonObject requireObject(JsonObject json, String key) {
        require(json.has(key) && json.get(key).isJsonObject(), key);
        return json.getAsJsonObject(key);
    }

    public static JsonObject parseObject(byte[] bytes) {
        JsonObject json = JSON.fromJson(new String(bytes, StandardCharsets.UTF_8), JsonObject.class);
        require(json != null, "JSON object");
        return json;
    }

    public static String requireString(JsonObject json, String key) {
        require(json.has(key) && json.get(key).isJsonPrimitive() && json.getAsJsonPrimitive(key).isString(), key);
        return json.get(key).getAsString();
    }

    public static long requireNumber(JsonObject json, String key) {
        require(json.has(key) && json.get(key).isJsonPrimitive() && json.getAsJsonPrimitive(key).isNumber(), key);
        return Long.parseLong(json.get(key).getAsString());
    }

    public static boolean requireBoolean(JsonObject json, String key) {
        require(json.has(key) && json.get(key).isJsonPrimitive() && json.getAsJsonPrimitive(key).isBoolean(), key);
        return json.get(key).getAsBoolean();
    }

    public static void requireAllowedKeys(JsonObject json, Set<String> allowed) {
        require(allowed.containsAll(json.keySet()), "unexpected field");
    }

    public static String requireHash(String value, String field) {
        require(HASH.matcher(value).matches(), field);
        return value;
    }

    public static String requireCommit(String value, String field) {
        require(COMMIT.matcher(value).matches(), field);
        return value;
    }

    public static void require(boolean condition, String field) {
        if (!condition) {
            throw new IllegalArgumentException("Invalid native manifest " + field);
        }
    }

    public static String sha256(byte[] bytes) {
        return HexFormat.of().formatHex(newDigest().digest(bytes));
    }

    public static String sha256(Path path) throws IOException {
        MessageDigest checksum = newDigest();
        try (InputStream input = Files.newInputStream(path)) {
            byte[] buffer = new byte[64 * 1024];
            int read;
            while ((read = input.read(buffer)) != -1) {
                checksum.update(buffer, 0, read);
            }
        }
        return HexFormat.of().formatHex(checksum.digest());
    }

    public static MessageDigest newDigest() {
        try {
            return MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException impossible) {
            throw new AssertionError(impossible);
        }
    }
}
