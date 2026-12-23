package dev.luciora.bridge;

import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Optional;

import dev.luciora.bridge.NativeManifest.Entry;

record NativeLibraryLocator(Path library, boolean temporary) implements AutoCloseable {
    private static final String MANIFEST = "native-manifest.json";
    private static final String HASHES = "META-INF/luciora-native-hashes.json";

    static Optional<NativeLibraryLocator> locate(NativePlatform platform, String directory, ClassLoader loader) throws IOException {
        return locate(platform, directory, null, loader);
    }

    static Optional<NativeLibraryLocator> locate(NativePlatform platform, String directory, Path gameDirectory,
                                                  ClassLoader loader) throws IOException {
        if (directory != null && !directory.isBlank()) {
            Path root = Path.of(directory).toRealPath();
            String id = NativeManifest.contentId(Files.readAllBytes(root.resolve("current.json")));
            Path snapshot = root.resolve(id).toRealPath();
            if (!snapshot.startsWith(root)) {
                throw new IOException("Native snapshot outside stage directory");
            }
            NativeManifest manifest = NativeManifest.parse(Files.readAllBytes(snapshot.resolve(MANIFEST)), id, platform, false);
            for (Entry license : manifest.licenses()) {
                verify(snapshot, license);
            }
            return Optional.of(new NativeLibraryLocator(verify(snapshot, manifest.library()), false));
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

    private static Path verify(Path directory, Entry entry) throws IOException {
        Path file = directory.resolve(entry.path()).toRealPath();
        if (!file.startsWith(directory) || Files.size(file) != entry.size()) {
            throw new IOException("Invalid native file " + entry.path());
        }
        try (InputStream input = Files.newInputStream(file)) {
            entry.verify(input);
        }
        return file;
    }

    private static void extract(ClassLoader loader, String prefix, Path directory, Entry entry) throws IOException {
        try (InputStream input = open(loader, prefix + entry.path())) {
            Files.copy(input, directory.resolve(entry.path()));
        }
        verify(directory, entry);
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
