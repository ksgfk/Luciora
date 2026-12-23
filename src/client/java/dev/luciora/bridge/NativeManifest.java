package dev.luciora.bridge;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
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

import com.google.gson.Gson;
import com.google.gson.GsonBuilder;
import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.Strictness;

record NativeManifest(Entry library, List<Entry> licenses) {
    private static final Gson JSON = new GsonBuilder().setStrictness(Strictness.STRICT).create();
    private static final Pattern HASH = Pattern.compile("[0-9a-f]{64}");
    private static final Pattern FILE = Pattern.compile("[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)*");

    record Entry(String path, long size, String sha256) {
        void verify(InputStream input) throws IOException {
            MessageDigest digest = newDigest();
            long bytes = new DigestInputStream(input, digest).transferTo(OutputStream.nullOutputStream());
            if (bytes != size || !HexFormat.of().formatHex(digest.digest()).equals(sha256)) {
                throw new IOException("Native payload mismatch for " + path);
            }
        }
    }

    static String contentId(byte[] pointer) {
        JsonObject json = object(pointer);
        String id = string(json, "contentId");
        require(number(json, "schemaVersion") == 1 && HASH.matcher(id).matches(), "current.json");
        return id;
    }

    static String packagedHash(byte[] index, String path) {
        String hash = string(object(index), path);
        require(HASH.matcher(hash).matches(), path);
        return hash;
    }

    private static final Set<String> PACKAGED_FIELDS = Set.of(
            "schemaVersion", "platform", "configuration", "crt", "profilerEnabled", "scene", "runtime");
    private static final Set<String> SCENE_FIELDS = Set.of(
            "schemaVersion", "platform", "abiVersion", "abiInfoSize", "configuration", "crt",
            "buildId", "toolchain", "profilerEnabled", "files", "licenses", "systemDependencies");

    static NativeManifest parse(byte[] bytes, String expectedHash, NativePlatform platform, boolean packaged) {
        require(sha256(bytes).equals(expectedHash), "manifest SHA-256");
        JsonObject json = object(bytes);
        if (!packaged) {
            return parseScene(json, platform, false);
        }
        require(number(json, "schemaVersion") == 5 && string(json, "platform").equals(platform.id), "platform or schema");
        require(string(json, "configuration").equals("Release")
                && string(json, "crt").equals(platform.crt("Release"))
                && !bool(json, "profilerEnabled"), "distribution build");
        require(PACKAGED_FIELDS.containsAll(json.keySet()), "unexpected field");
        require(json.has("scene") && json.get("scene").isJsonObject(), "scene");
        require(!json.has("runtime") || json.get("runtime").isJsonObject(), "runtime");
        return parseScene(json.getAsJsonObject("scene"), platform, true);
    }

    private static NativeManifest parseScene(JsonObject json, NativePlatform platform, boolean packaged) {
        require(number(json, "schemaVersion") == 4 && string(json, "platform").equals(platform.id), "platform or schema");
        require(number(json, "abiVersion") == NativeBindings.ABI_VERSION
                && number(json, "abiInfoSize") == NativeBindings.ABI_INFO_SIZE, "ABI");
        String configuration = string(json, "configuration");
        require((configuration.equals("Debug") || configuration.equals("Release"))
                && string(json, "crt").equals(platform.crt(configuration)), "configuration or CRT");
        require(HASH.matcher(string(json, "buildId")).matches()
                && !string(json, "toolchain").isBlank(), "build identity");
        require(SCENE_FIELDS.containsAll(json.keySet()), "unexpected field");
        boolean profiler = bool(json, "profilerEnabled");
        require(!packaged || (configuration.equals("Release") && !profiler), "distribution build");

        Set<String> seen = new HashSet<>();
        List<Entry> files = entries(json, "files", seen);
        List<Entry> licenses = entries(json, "licenses", seen);
        require(files.size() == 1 && files.getFirst().path.equals(platform.library), "scene library");
        require(licenses.size() == 1 && licenses.getFirst().path.equals("licenses/LICENSE"), "licenses");
        return new NativeManifest(files.getFirst(), licenses);
    }

    private static List<Entry> entries(JsonObject json, String group, Set<String> seen) {
        require(json.has(group) && json.get(group).isJsonArray(), group);
        List<Entry> result = new ArrayList<>();
        for (JsonElement element : json.getAsJsonArray(group)) {
            JsonObject file = element.getAsJsonObject();
            String path = string(file, "path");
            long size = number(file, "size");
            String hash = string(file, "sha256");
            require(FILE.matcher(path).matches() && !path.startsWith(".") && !path.contains("/.")
                    && seen.add(path.toLowerCase(Locale.ROOT)), "file path " + path);
            require(size > 0 && size <= (1L << 30) && HASH.matcher(hash).matches(), "file metadata " + path);
            result.add(new Entry(path, size, hash));
        }
        return List.copyOf(result);
    }

    private static JsonObject object(byte[] bytes) {
        JsonObject json = JSON.fromJson(new String(bytes, StandardCharsets.UTF_8), JsonObject.class);
        require(json != null, "JSON object");
        return json;
    }

    private static String string(JsonObject json, String key) {
        require(json.has(key) && json.getAsJsonPrimitive(key).isString(), key);
        return json.get(key).getAsString();
    }

    private static long number(JsonObject json, String key) {
        require(json.has(key) && json.getAsJsonPrimitive(key).isNumber(), key);
        return Long.parseLong(json.get(key).getAsString());
    }

    private static boolean bool(JsonObject json, String key) {
        require(json.has(key) && json.getAsJsonPrimitive(key).isBoolean(), key);
        return json.get(key).getAsBoolean();
    }

    private static void require(boolean condition, String field) {
        if (!condition) {
            throw new IllegalArgumentException("Invalid native manifest " + field);
        }
    }

    static String sha256(byte[] bytes) {
        return HexFormat.of().formatHex(newDigest().digest(bytes));
    }

    private static MessageDigest newDigest() {
        try {
            return MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException impossible) {
            throw new AssertionError(impossible);
        }
    }
}
