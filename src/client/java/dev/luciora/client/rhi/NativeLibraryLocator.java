package dev.luciora.client.rhi;

import dev.luciora.bridge.NativePlatform;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import java.io.DataInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.AtomicMoveNotSupportedException;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.HexFormat;
import java.util.Optional;
import java.util.Set;
import net.fabricmc.loader.api.ModContainer;

public final class NativeLibraryLocator {
    public record Payload(Path libraryPath, NativeManifest manifest, String source) {
    }

    public record Availability(boolean available, String description) {}

    private record Source(Path directory, String description, NativeManifest manifest, byte[] metadata) {}

    private final Path gameDirectory;
    private final ModContainer mod;

    public NativeLibraryLocator(Path gameDirectory, ModContainer mod) {
        this.gameDirectory = gameDirectory;
        this.mod = mod;
    }

    /** Inspect the manifest and file sizes without extracting libraries or touching the GPU. */
    public Availability availability() {
        String host = NativePlatform.hostDescription();
        try {
            if (findSource().isPresent())
                return new Availability(true, host);
            return new Availability(false, host + ": no bundled " + NativePlatform.current().id() + " native payload");
        } catch (IOException | RuntimeException failure) {
            return new Availability(false, host + ": " + failure.getMessage());
        }
    }

    private Optional<Source> findSource() throws IOException {
        var platform = NativePlatform.current();
        String development = System.getProperty("luciora.rhi.dir");
        Path sourceDirectory;
        byte[] metadata;
        String source;
        if (development != null) {
            if (development.isBlank())
                throw new IOException("luciora.rhi.dir is empty");
            sourceDirectory = Path.of(development).toAbsolutePath().normalize();
            source = "development directory " + sourceDirectory;
            if (!Files.isRegularFile(sourceDirectory.resolve("native-manifest.json"))) {
                Path pointer = sourceDirectory.resolve("current.json");
                JsonObject current = JsonParser.parseString(new String(readSmallFile(pointer), StandardCharsets.UTF_8)).getAsJsonObject();
                String content = current.get("contentId").getAsString();
                if (current.get("schemaVersion").getAsInt() != 1 || !content.matches("[0-9a-f]{64}")) {
                    throw new IOException("Invalid native stage pointer: " + pointer);
                }
                sourceDirectory = sourceDirectory.resolve(content);
                if (!sha256(sourceDirectory.resolve("native-manifest.json")).equals(content)) {
                    throw new IOException("Native stage manifest does not match current.json");
                }
            }
            metadata = readSmallFile(sourceDirectory.resolve("native-manifest.json"));
        } else {
            Optional<Path> embedded = mod.findPath("natives/" + platform.id() + "/native-manifest.json");
            if (embedded.isEmpty())
                return Optional.empty();
            Path manifestPath = embedded.get();
            sourceDirectory = manifestPath.getParent();
            source = "Luciora mod JAR";
            JsonObject wrapper = JsonParser.parseString(new String(readSmallFile(manifestPath), StandardCharsets.UTF_8)).getAsJsonObject();
            if (wrapper.get("schemaVersion").getAsInt() != 5
                    || !wrapper.get("platform").getAsString().equals(platform.id())
                    || !wrapper.get("configuration").getAsString().equals("Release")
                    || !platform.validCrt("Release", wrapper.get("crt").getAsString())
                    || !wrapper.get("profilerEnabled").getAsJsonPrimitive().isBoolean()
                    || wrapper.get("profilerEnabled").getAsBoolean()
                    || !Set.of("schemaVersion", "platform", "configuration", "crt", "profilerEnabled", "scene", "runtime").containsAll(wrapper.keySet())) {
                throw new IOException("Invalid packaged native-manifest.json");
            }
            if (!wrapper.has("runtime"))
                return Optional.empty();
            if (!wrapper.get("runtime").isJsonObject())
                throw new IOException("Invalid runtime entry in native-manifest.json");
            metadata = wrapper.getAsJsonObject("runtime").toString().getBytes(StandardCharsets.UTF_8);
        }
        NativeManifest manifest = NativeManifest.parse(metadata);
        if (!manifest.platform().equals(platform.id()))
            throw new IOException("Native payload " + manifest.platform() + " does not match host " + platform.id());
        for (var entry : manifest.payloadFiles()) {
            Path file = sourceDirectory.resolve(entry.path());
            if (!Files.isRegularFile(file) || Files.size(file) != entry.size())
                throw new IOException("Missing or incomplete native payload: " + file);
        }
        return Optional.of(new Source(sourceDirectory, source, manifest, metadata));
    }

    public Optional<Payload> locate() throws IOException {
        var found = findSource();
        if (found.isEmpty())
            return Optional.empty();
        var source = found.get();
        byte[] manifestBytes = source.metadata();
        var manifest = source.manifest();
        String content = HexFormat.of().formatHex(newDigest().digest(manifestBytes));
        Path cacheRoot = gameDirectory.resolve(".luciora/natives").resolve(manifest.platform()).toAbsolutePath().normalize();
        Files.createDirectories(cacheRoot);
        Path destination = cacheRoot.resolve(content);
        Path lockPath = cacheRoot.resolve(content + ".lock");
        try (FileChannel channel = FileChannel.open(lockPath, StandardOpenOption.CREATE, StandardOpenOption.WRITE);
             var lock = channel.lock()) {
            if (Files.exists(destination)) {
                verifyCache(destination, manifest, content);
            } else {
                Path temporary = Files.createTempDirectory(cacheRoot, ".extract-");
                try {
                    for (var entry : manifest.payloadFiles())
                        copyLibrary(source.directory().resolve(entry.path()), temporary.resolve(entry.path()), entry);
                    Files.write(temporary.resolve("native-manifest.json"), manifestBytes, StandardOpenOption.CREATE_NEW);
                    verifyCache(temporary, manifest, content);
                    try {
                        Files.move(temporary, destination, StandardCopyOption.ATOMIC_MOVE);
                    } catch (AtomicMoveNotSupportedException unsupported) {
                        Files.move(temporary, destination);
                    }
                } finally {
                    if (Files.exists(temporary, LinkOption.NOFOLLOW_LINKS)) {
                        for (var entry : manifest.payloadFiles())
                            Files.deleteIfExists(temporary.resolve(entry.path()));
                        Files.deleteIfExists(temporary.resolve("native-manifest.json"));
                        Files.delete(temporary);
                    }
                }
            }
        }
        return Optional.of(new Payload(destination.resolve(manifest.library().path()), manifest, source.description()));
    }

    private void verifyCache(Path directory, NativeManifest manifest, String content) throws IOException {
        if (Files.isSymbolicLink(directory) || !sha256(directory.resolve("native-manifest.json")).equals(content)) {
            throw new IOException("Native cache is incomplete or changed: " + directory + "; remove it only after all clients have stopped");
        }
        for (var entry : manifest.payloadFiles()) {
            Path file = directory.resolve(entry.path());
            if (!Files.isRegularFile(file, LinkOption.NOFOLLOW_LINKS) || Files.size(file) != entry.size() || !sha256(file).equals(entry.sha256()))
                throw new IOException("Native cache is incomplete or changed: " + file);
        }
    }

    private void copyLibrary(Path source, Path destination, NativeManifest.FileEntry entry) throws IOException {
        try (InputStream input = Files.newInputStream(source);
             OutputStream output = Files.newOutputStream(destination, StandardOpenOption.CREATE_NEW)) {
            byte[] buffer = new byte[64 * 1024];
            long count = 0;
            int read;
            while ((read = input.read(buffer)) != -1) {
                count += read;
                if (count > entry.size())
                    throw new IOException("Native library is larger than its manifest: " + source);
                output.write(buffer, 0, read);
            }
            if (count != entry.size())
                throw new IOException("Native library size mismatch: " + source);
        }
    }

    private byte[] readSmallFile(Path path) throws IOException {
        long size = Files.size(path);
        if (size > 1024 * 1024)
            throw new IOException("Native metadata exceeds 1 MiB: " + path);
        byte[] bytes = new byte[(int)size];
        try (var input = new DataInputStream(Files.newInputStream(path))) {
            input.readFully(bytes);
            if (input.read() != -1)
                throw new IOException("Native metadata changed while reading: " + path);
        }
        return bytes;
    }

    private String sha256(Path path) throws IOException {
        MessageDigest checksum = newDigest();
        try (InputStream input = Files.newInputStream(path)) {
            byte[] buffer = new byte[64 * 1024];
            int read;
            while ((read = input.read(buffer)) != -1)
                checksum.update(buffer, 0, read);
        }
        return HexFormat.of().formatHex(checksum.digest());
    }

    private MessageDigest newDigest() {
        try {
            return MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException unavailable) {
            throw new IllegalStateException("JVM does not provide SHA-256", unavailable);
        }
    }
}
