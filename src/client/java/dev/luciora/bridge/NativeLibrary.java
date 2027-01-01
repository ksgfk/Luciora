package dev.luciora.bridge;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.foreign.Arena;
import java.lang.foreign.SymbolLookup;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.security.DigestInputStream;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.HexFormat;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Set;

final class NativeLibrary {
    private static final String PLATFORM = "windows-x64";
    // Windows resolves indirect imports by module name. Load each dependency by absolute path first.
    static final List<String> LIBRARIES = List.of(
            "luisa-core.dll", "luisa-ext-dxil-builder.dll", "luisa-ast.dll", "luisa-xir.dll",
            "luisa-runtime.dll", "luisa-dsl.dll", "luciora-shader-codegen.dll", "luciora-runtime.dll");
    private static SymbolLookup runtime;

    private NativeLibrary() {}

    static synchronized SymbolLookup load(Path cacheRoot) throws IOException, NoSuchAlgorithmException {
        if (runtime != null) return runtime;
        if (!System.getProperty("os.name").startsWith("Windows") || !Set.of("amd64", "x86_64").contains(System.getProperty("os.arch"))) {
            throw new IOException("Luciora requires Windows x64");
        }
        String override = System.getProperty("luciora.runtime");
        Path main = override == null ? extract(cacheRoot).resolve(LIBRARIES.getLast()) : Path.of(override).toRealPath();
        var paths = new ArrayList<Path>();
        for (String name : LIBRARIES) {
            Path file = name.equals(LIBRARIES.getLast()) ? main : main.resolveSibling(name);
            if (!Files.isRegularFile(file)) throw new IOException("Missing Luciora native library: " + file);
            paths.add(file.toRealPath());
        }
        // Process lifetime: RadRay, LC and their loader globals must remain mapped together.
        SymbolLookup lookup = null;
        for (Path file : paths) {
            try {
                lookup = SymbolLookup.libraryLookup(file, Arena.global());
            } catch (IllegalArgumentException | UnsatisfiedLinkError failure) {
                throw new IOException("Cannot load Luciora native library: " + file, failure);
            }
        }
        runtime = lookup;
        return runtime;
    }

    private static InputStream resource(String name) throws IOException {
        String path = "/META-INF/luciora/natives/" + PLATFORM + "/" + name;
        InputStream stream = NativeLibrary.class.getResourceAsStream(path);
        if (stream == null) throw new IOException("Missing " + path);
        return stream;
    }

    private static byte[] digest(InputStream input, MessageDigest sha) throws IOException {
        try (var stream = new DigestInputStream(input, sha)) {
            stream.transferTo(OutputStream.nullOutputStream());
            return sha.digest();
        }
    }

    private static Path extract(Path cacheRoot) throws IOException, NoSuchAlgorithmException {
        MessageDigest bundle = MessageDigest.getInstance("SHA-256");
        MessageDigest sha = MessageDigest.getInstance("SHA-256");
        var hashes = new LinkedHashMap<String, byte[]>();
        for (String name : LIBRARIES) {
            byte[] hash = digest(resource(name), sha);
            hashes.put(name, hash);
            bundle.update(name.getBytes(StandardCharsets.UTF_8));
            bundle.update((byte) 0);
            bundle.update(hash);
        }
        Path root = Files.createDirectories(cacheRoot.resolve(PLATFORM));
        Path dir = root.resolve(HexFormat.of().formatHex(bundle.digest()));
        // Two game processes may be starting from the same installation.
        try (var channel = FileChannel.open(root.resolve("extract.lock"), StandardOpenOption.CREATE, StandardOpenOption.WRITE);
             var lock = channel.lock()) {
            Files.createDirectories(dir);
            for (var entry : hashes.entrySet()) {
                String name = entry.getKey();
                Path target = dir.resolve(name);
                if (Files.isRegularFile(target) && MessageDigest.isEqual(entry.getValue(), digest(Files.newInputStream(target), sha))) continue;
                Path tmp = Files.createTempFile(dir, name, ".part");
                try (var input = new DigestInputStream(resource(name), sha)) {
                    Files.copy(input, tmp, StandardCopyOption.REPLACE_EXISTING);
                    if (!MessageDigest.isEqual(entry.getValue(), sha.digest())) throw new IOException("Native resource changed: " + name);
                    Files.move(tmp, target, StandardCopyOption.REPLACE_EXISTING);
                } finally {
                    Files.deleteIfExists(tmp);
                }
            }
        }
        return dir;
    }
}
