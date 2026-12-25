package dev.luciora.bridge;

import com.google.gson.JsonObject;
import dev.luciora.bridge.NativeManifest.Component;
import dev.luciora.bridge.NativeManifest.Entry;

import java.io.DataInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.foreign.Arena;
import java.lang.foreign.SymbolLookup;
import java.nio.channels.FileChannel;
import java.nio.file.AtomicMoveNotSupportedException;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Optional;
import java.util.Set;

public final class NativeLibraryLocator {
    public static final String MANIFEST = "native-manifest.json";
    public static final String HASHES = "META-INF/luciora-native-hashes.json";
    private static final String RHI_LICENSE_PREFIX = "META-INF/licenses/luciora-native/rhi/";

    public record Payload(Path library, List<Path> companions, NativeManifest manifest, Component component,
                          String source, boolean temporary) implements AutoCloseable {
        public SymbolLookup loadLibrary(Arena arena) {
            NativePlatform platform = manifest.platform();
            for (Path companion : companions) {
                SymbolLookup.libraryLookup(platform.libraryLookupPath(companion), arena);
            }
            return SymbolLookup.libraryLookup(platform.libraryLookupPath(library), arena);
        }

        @Override
        public void close() throws IOException {
            if (!temporary) {
                return;
            }
            for (Path companion : companions) {
                Files.deleteIfExists(companion);
            }
            Files.deleteIfExists(library);
            Path parent = library.getParent();
            Files.deleteIfExists(parent.resolve(MANIFEST));
            Files.deleteIfExists(parent);
        }
    }

    public record Availability(boolean available, String description) {}

    private NativeLibraryLocator() {}

    public static Optional<Payload> locateScene(NativePlatform platform, String directory, Path gameDirectory, ClassLoader loader) throws IOException {
        return locate(platform, directory, gameDirectory, loader, false);
    }

    public static Optional<Payload> locateRuntime(NativePlatform platform, String directory, Path gameDirectory, ClassLoader loader) throws IOException {
        return locate(platform, directory, gameDirectory, loader, true);
    }

    public static Availability checkRuntime(NativePlatform platform, String directory, ClassLoader loader) {
        String host = NativePlatform.hostDescription();
        try {
            if (directory != null && !directory.isBlank()) {
                Path snapshot = resolveStageSnapshot(Path.of(directory));
                NativeManifest manifest = NativeManifest.parse(readSmallFile(snapshot.resolve(MANIFEST)), snapshot.getFileName().toString(), platform, false);
                if (!manifest.hasRuntime()) {
                    return new Availability(false, host + ": staged native snapshot has no runtime component");
                }
                for (Entry entry : manifest.runtime().payloadFiles()) {
                    verifyFile(snapshot, entry);
                }
                return new Availability(true, host);
            }
            String prefix = "natives/" + platform.id + "/";
            String manifestName = prefix + MANIFEST;
            if (loader.getResource(manifestName) == null) {
                return new Availability(false, host + ": no bundled " + platform.id + " native payload");
            }
            JsonObject hashes = NativeManifest.packagedHashes(read(loader, HASHES));
            String expectedHash = NativeManifest.requireHash(NativeManifest.requireString(hashes, manifestName), manifestName);
            NativeManifest manifest = NativeManifest.parse(read(loader, manifestName), expectedHash, platform, true);
            if (!manifest.hasRuntime()) {
                return new Availability(false, host + ": bundled " + platform.id + " payload has no runtime component");
            }
            verifyPackagedLicenses(loader, manifest, hashes);
            return new Availability(true, host);
        } catch (IOException | RuntimeException failure) {
            return new Availability(false, host + ": " + failure.getMessage());
        }
    }

    private static Optional<Payload> locate(NativePlatform platform, String directory, Path gameDirectory, ClassLoader loader, boolean wantRuntime) throws IOException {
        if (directory != null && !directory.isBlank()) {
            Path root = Path.of(directory).toRealPath();
            Path snapshot = resolveStageSnapshot(root);
            String id = snapshot.getFileName().toString();
            NativeManifest manifest = NativeManifest.parse(readSmallFile(snapshot.resolve(MANIFEST)), id, platform, false);
            Component component = selectComponent(manifest, wantRuntime);
            if (component == null) {
                return Optional.empty();
            }
            for (Entry license : manifest.licenses()) {
                verifyFile(snapshot, license);
            }
            List<Path> companions = new ArrayList<>(component.companions().size());
            for (Entry companion : component.companions()) {
                companions.add(verifyFile(snapshot, companion));
            }
            Path library = verifyFile(snapshot, component.library());
            return Optional.of(new Payload(library, List.copyOf(companions), manifest, component, "development stage " + root, false));
        }

        String prefix = "natives/" + platform.id + "/";
        String name = prefix + MANIFEST;
        if (loader.getResource(name) == null) {
            return Optional.empty();
        }
        JsonObject hashes = NativeManifest.packagedHashes(read(loader, HASHES));
        String hash = NativeManifest.requireHash(NativeManifest.requireString(hashes, name), name);
        byte[] manifestBytes = read(loader, name);
        NativeManifest manifest = NativeManifest.parse(manifestBytes, hash, platform, true);
        Component component = selectComponent(manifest, wantRuntime);
        if (component == null) {
            return Optional.empty();
        }
        verifyPackagedLicenses(loader, manifest, hashes);

        if (gameDirectory == null) {
            Path temp = Files.createTempDirectory("luciora-").toRealPath();
            List<Path> companions = new ArrayList<>(component.companions().size());
            Path library = temp.resolve(component.library().path());
            for (Entry companion : component.companions()) {
                companions.add(temp.resolve(companion.path()));
            }
            Payload payload = new Payload(library, List.copyOf(companions), manifest, component, "Luciora mod JAR", true);
            try {
                for (Entry entry : component.payloadFiles()) {
                    extract(loader, prefix, temp, entry);
                }
                return Optional.of(payload);
            } catch (IOException | RuntimeException | Error failure) {
                payload.close();
                throw failure;
            }
        }

        Path destination = extractCached(gameDirectory, platform.id, loader, prefix, manifest.allBinaryEntries(), manifestBytes);
        List<Path> companions = new ArrayList<>(component.companions().size());
        for (Entry companion : component.companions()) {
            companions.add(destination.resolve(companion.path()));
        }
        return Optional.of(new Payload(destination.resolve(component.library().path()), List.copyOf(companions), manifest, component, "Luciora mod JAR", false));
    }

    private static Component selectComponent(NativeManifest manifest, boolean wantRuntime) {
        return wantRuntime ? manifest.runtime() : manifest.scene();
    }

    private static void verifyPackagedLicenses(ClassLoader loader, NativeManifest manifest, JsonObject hashes) throws IOException {
        Set<String> declaredRhi = new HashSet<>();
        for (Entry license : manifest.licenses()) {
            String resource = "META-INF/licenses/luciora-native/" + license.path().substring("licenses/".length());
            if (resource.startsWith(RHI_LICENSE_PREFIX)) {
                String expected = NativeManifest.requireHash(NativeManifest.requireString(hashes, resource), resource);
                if (!expected.equals(license.sha256())) {
                    throw new IOException("Packaged license hash mismatch: " + resource);
                }
                declaredRhi.add(resource);
            }
            try (InputStream input = open(loader, resource)) {
                license.verify(input);
            }
        }
        if (manifest.hasRuntime()) {
            for (var entry : hashes.entrySet()) {
                if (entry.getKey().startsWith(RHI_LICENSE_PREFIX) && !declaredRhi.contains(entry.getKey())) {
                    throw new IOException("Unlisted packaged RHI license: " + entry.getKey());
                }
            }
        }
    }

    public static Path resolveStageSnapshot(Path root) throws IOException {
        Path normalizedRoot = root.toRealPath();
        String id = NativeManifest.contentId(readSmallFile(normalizedRoot.resolve("current.json")));
        Path snapshot = normalizedRoot.resolve(id).toRealPath();
        if (!snapshot.startsWith(normalizedRoot)) {
            throw new IOException("Native snapshot outside stage directory");
        }
        if (!NativeManifest.sha256(snapshot.resolve(MANIFEST)).equals(id)) {
            throw new IllegalArgumentException("Native stage manifest does not match current.json");
        }
        return snapshot;
    }

    public static Path verifyFile(Path directory, Entry entry) throws IOException {
        Path normalizedRoot = directory.toRealPath();
        Path file = normalizedRoot.resolve(entry.path()).toRealPath();
        if (!file.startsWith(normalizedRoot) || !Files.isRegularFile(file, LinkOption.NOFOLLOW_LINKS) || Files.size(file) != entry.size()) {
            throw new IOException("Invalid native file " + entry.path());
        }
        try (InputStream input = Files.newInputStream(file)) {
            entry.verify(input);
        }
        return file;
    }

    private static Path extractCached(Path gameDirectory, String platformId, ClassLoader loader, String prefix, List<Entry> files, byte[] manifestBytes) throws IOException {
        String content = NativeManifest.sha256(manifestBytes);
        Path cacheRoot = gameDirectory.resolve(".luciora/natives").resolve(platformId).toAbsolutePath().normalize();
        Files.createDirectories(cacheRoot);
        Path destination = cacheRoot.resolve(content);
        Path lockPath = cacheRoot.resolve(content + ".lock");
        try (FileChannel channel = FileChannel.open(lockPath, StandardOpenOption.CREATE, StandardOpenOption.WRITE); var lock = channel.lock()) {
            if (Files.exists(destination)) {
                verifyCache(destination, files, content);
            } else {
                Path temporary = Files.createTempDirectory(cacheRoot, ".extract-");
                try {
                    for (Entry entry : files) {
                        extractBounded(loader, prefix + entry.path(), temporary.resolve(entry.path()), entry);
                    }
                    Files.write(temporary.resolve(MANIFEST), manifestBytes, StandardOpenOption.CREATE_NEW);
                    verifyCache(temporary, files, content);
                    try {
                        Files.move(temporary, destination, StandardCopyOption.ATOMIC_MOVE);
                    } catch (AtomicMoveNotSupportedException unsupported) {
                        Files.move(temporary, destination);
                    }
                } finally {
                    if (Files.exists(temporary, LinkOption.NOFOLLOW_LINKS)) {
                        for (Entry entry : files) {
                            Files.deleteIfExists(temporary.resolve(entry.path()));
                        }
                        Files.deleteIfExists(temporary.resolve(MANIFEST));
                        Files.delete(temporary);
                    }
                }
            }
        }
        return destination;
    }

    private static void verifyCache(Path directory, List<Entry> files, String content) throws IOException {
        if (Files.isSymbolicLink(directory) || !NativeManifest.sha256(directory.resolve(MANIFEST)).equals(content)) {
            throw new IOException("Native cache is incomplete or changed: " + directory + "; remove it only after all clients have stopped");
        }
        for (Entry entry : files) {
            Path file = directory.resolve(entry.path());
            if (!Files.isRegularFile(file, LinkOption.NOFOLLOW_LINKS) || Files.size(file) != entry.size()) {
                throw new IOException("Native cache is incomplete or changed: " + file);
            }
            try (InputStream input = Files.newInputStream(file)) {
                entry.verify(input);
            }
        }
    }

    private static void extractBounded(ClassLoader loader, String resource, Path destination, Entry entry) throws IOException {
        try (InputStream input = open(loader, resource); OutputStream output = Files.newOutputStream(destination, StandardOpenOption.CREATE_NEW)) {
            byte[] buffer = new byte[64 * 1024];
            long count = 0;
            int read;
            while ((read = input.read(buffer)) != -1) {
                count += read;
                if (count > entry.size()) {
                    throw new IOException("Native library is larger than its manifest: " + resource);
                }
                output.write(buffer, 0, read);
            }
            if (count != entry.size()) {
                throw new IOException("Native library size mismatch: " + resource);
            }
        }
    }

    public static byte[] readSmallFile(Path path) throws IOException {
        long size = Files.size(path);
        if (size > 1024 * 1024) {
            throw new IOException("Native metadata exceeds 1 MiB: " + path);
        }
        byte[] bytes = new byte[(int) size];
        try (var input = new DataInputStream(Files.newInputStream(path))) {
            input.readFully(bytes);
            if (input.read() != -1) {
                throw new IOException("Native metadata changed while reading: " + path);
            }
        }
        return bytes;
    }

    private static void extract(ClassLoader loader, String prefix, Path directory, Entry entry) throws IOException {
        try (InputStream input = open(loader, prefix + entry.path())) {
            Files.copy(input, directory.resolve(entry.path()));
        }
        verifyFile(directory, entry);
    }

    private static byte[] read(ClassLoader loader, String name) throws IOException {
        try (InputStream input = open(loader, name)) {
            return input.readAllBytes();
        }
    }

    private static InputStream open(ClassLoader loader, String name) throws IOException {
        InputStream input = loader.getResourceAsStream(name);
        if (input == null) {
            throw new IOException("Missing native resource " + name);
        }
        return input;
    }
}
