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

public record NativeManifest(Entry library, List<Entry> licenses) {
    private static final Gson JSON = new GsonBuilder().setStrictness(Strictness.STRICT).create();
    private static final Pattern HASH = Pattern.compile("[0-9a-f]{64}");
    private static final Pattern COMMIT = Pattern.compile("[0-9a-f]{40}");
    private static final Pattern FILE = Pattern.compile("[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)*");

    public record Entry(String path, long size, String sha256) {
        public void verify(InputStream input) throws IOException {
            MessageDigest digest = newDigest();
            long bytes = new DigestInputStream(input, digest).transferTo(OutputStream.nullOutputStream());
            if (bytes != size || !HexFormat.of().formatHex(digest.digest()).equals(sha256)) {
                throw new IOException("Native payload mismatch for " + path);
            }
        }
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

    private static final Set<String> PACKAGED_FIELDS = Set.of("schemaVersion", "platform", "configuration", "crt", "profilerEnabled", "scene", "runtime");
    private static final Set<String> SCENE_FIELDS = Set.of("schemaVersion", "platform", "abiVersion", "abiInfoSize", "configuration", "crt", "buildId", "toolchain", "profilerEnabled", "files", "licenses", "systemDependencies");

    public static JsonObject parsePackagedWrapper(byte[] bytes, String expectedHash, NativePlatform platform) {
        require(sha256(bytes).equals(expectedHash), "manifest SHA-256");
        JsonObject json = parseObject(bytes);
        require(requireNumber(json, "schemaVersion") == 5 && requireString(json, "platform").equals(platform.id), "platform or schema");
        require(requireString(json, "configuration").equals("Release") && requireString(json, "crt").equals(platform.crt("Release")) && !requireBoolean(json, "profilerEnabled"), "distribution build");
        requireAllowedKeys(json, PACKAGED_FIELDS);
        require(json.has("scene") && json.get("scene").isJsonObject(), "scene");
        require(!json.has("runtime") || json.get("runtime").isJsonObject(), "runtime");
        return json;
    }

    static NativeManifest parse(byte[] bytes, String expectedHash, NativePlatform platform, boolean packaged) {
        if (!packaged) {
            require(sha256(bytes).equals(expectedHash), "manifest SHA-256");
            return parseScene(parseObject(bytes), platform, false);
        }
        return parseScene(parsePackagedWrapper(bytes, expectedHash, platform).getAsJsonObject("scene"), platform, true);
    }

    private static NativeManifest parseScene(JsonObject json, NativePlatform platform, boolean packaged) {
        require(requireNumber(json, "schemaVersion") == 4 && requireString(json, "platform").equals(platform.id), "platform or schema");
        require(requireNumber(json, "abiVersion") == NativeBindings.ABI_VERSION && requireNumber(json, "abiInfoSize") == NativeBindings.ABI_INFO_SIZE, "ABI");
        String configuration = requireString(json, "configuration");
        require((configuration.equals("Debug") || configuration.equals("Release")) && requireString(json, "crt").equals(platform.crt(configuration)), "configuration or CRT");
        requireHash(requireString(json, "buildId"), "buildId");
        require(!requireString(json, "toolchain").isBlank(), "build identity");
        requireAllowedKeys(json, SCENE_FIELDS);
        boolean profiler = requireBoolean(json, "profilerEnabled");
        require(!packaged || (configuration.equals("Release") && !profiler), "distribution build");

        Set<String> seen = new HashSet<>();
        List<Entry> files = parseEntries(json, "files", seen);
        List<Entry> licenses = parseEntries(json, "licenses", seen);
        require(files.size() == 1 && files.getFirst().path.equals(platform.library), "scene library");
        require(licenses.size() == 1 && licenses.getFirst().path.equals("licenses/LICENSE"), "licenses");
        return new NativeManifest(files.getFirst(), licenses);
    }

    public static List<Entry> parseEntries(JsonObject json, String group, Set<String> seen) {
        require(json.has(group) && json.get(group).isJsonArray(), group);
        List<Entry> result = new ArrayList<>();
        for (JsonElement element : json.getAsJsonArray(group)) {
            require(element.isJsonObject(), group);
            JsonObject file = element.getAsJsonObject();
            requireAllowedKeys(file, Set.of("path", "size", "sha256"));
            String path = requireString(file, "path");
            long size = requireNumber(file, "size");
            String hash = requireHash(requireString(file, "sha256"), "file metadata " + path);
            require(FILE.matcher(path).matches() && !path.startsWith(".") && !path.contains("/.") && seen.add(path.toLowerCase(Locale.ROOT)), "file path " + path);
            require(size > 0 && size <= (1L << 30), "file metadata " + path);
            result.add(new Entry(path, size, hash));
        }
        return List.copyOf(result);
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
