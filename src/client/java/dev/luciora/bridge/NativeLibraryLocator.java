package dev.luciora.bridge;

import dev.luciora.bridge.NativeManifest.Entry;

import java.io.DataInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.channels.FileChannel;
import java.nio.file.AtomicMoveNotSupportedException;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.util.List;
import java.util.Optional;

public record NativeLibraryLocator(Path library, boolean temporary) implements AutoCloseable {
    public static final String MANIFEST = "native-manifest.json";
    public static final String HASHES = "META-INF/luciora-native-hashes.json";

    static Optional<NativeLibraryLocator> locate(NativePlatform platform, String directory, ClassLoader loader) throws IOException {
        return locate(platform, directory, null, loader);
    }

    static Optional<NativeLibraryLocator> locate(NativePlatform platform, String directory, Path gameDirectory, ClassLoader loader) throws IOException {
        if (directory != null && !directory.isBlank()) {
            Path root = Path.of(directory).toRealPath();
            Path snapshot = resolveStageSnapshot(root);
            String id = snapshot.getFileName().toString();
            NativeManifest manifest = NativeManifest.parse(readSmallFile(snapshot.resolve(MANIFEST)), id, platform, false);
            for (Entry license : manifest.licenses()) {
                verifyFile(snapshot, license);
            }
            return Optional.of(new NativeLibraryLocator(verifyFile(snapshot, manifest.library()), false));
        }

        String prefix = "natives/" + platform.id + "/";
        String name = prefix + MANIFEST;
        if (loader.getResource(name) == null) {
            return Optional.empty();
        }
        String hash = NativeManifest.packagedHash(read(loader, HASHES), name);
        NativeManifest manifest = NativeManifest.parse(read(loader, name), hash, platform, true);
        for (Entry license : manifest.licenses()) {
            String resource = "META-INF/licenses/luciora-native/" + license.path().substring("licenses/".length());
            try (InputStream input = open(loader, resource)) {
                license.verify(input);
            }
        }
        Path temp;
        if (gameDirectory == null) {
            temp = Files.createTempDirectory("luciora-").toRealPath();
        } else {
            Path root = gameDirectory.resolve(".luciora/natives").resolve(platform.id);
            Files.createDirectories(root);
            // Each scene library is owned by one FFM arena and removed after unloading.
            temp = Files.createTempDirectory(root, "scene-").toRealPath();
        }
        NativeLibraryLocator payload = new NativeLibraryLocator(temp.resolve(platform.library), true);
        try {
            extract(loader, prefix, temp, manifest.library());
            return Optional.of(payload);
        } catch (IOException | RuntimeException | Error failure) {
            payload.close();
            throw failure;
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

    public static Path extractCached(Path gameDirectory, String platformId, Path sourceDirectory, List<Entry> files, byte[] manifestBytes) throws IOException {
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
                        copyBounded(sourceDirectory.resolve(entry.path()), temporary.resolve(entry.path()), entry);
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

    private static void copyBounded(Path source, Path destination, Entry entry) throws IOException {
        try (InputStream input = Files.newInputStream(source); OutputStream output = Files.newOutputStream(destination, StandardOpenOption.CREATE_NEW)) {
            byte[] buffer = new byte[64 * 1024];
            long count = 0;
            int read;
            while ((read = input.read(buffer)) != -1) {
                count += read;
                if (count > entry.size()) {
                    throw new IOException("Native library is larger than its manifest: " + source);
                }
                output.write(buffer, 0, read);
            }
            if (count != entry.size()) {
                throw new IOException("Native library size mismatch: " + source);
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

    @Override
    public void close() throws IOException {
        if (temporary) {
            Files.deleteIfExists(library);
            Files.deleteIfExists(library.getParent());
        }
    }
}
