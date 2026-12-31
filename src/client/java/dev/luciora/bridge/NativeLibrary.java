package dev.luciora.bridge;

import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.HexFormat;
import java.util.Objects;
import java.util.Set;

final class NativeLibrary {
    private NativeLibrary() {}

    static Path resolve(Path cacheRoot) throws IOException, NoSuchAlgorithmException {
        if (!Set.of("amd64", "x86_64").contains(System.getProperty("os.arch"))) {
            throw new IOException("Luciora requires x64");
        }
        String override = System.getProperty("luciora.runtime");
        if (override != null) return Path.of(override).toRealPath();
        Objects.requireNonNull(cacheRoot, "cacheRoot");
        String os = System.getProperty("os.name");
        String platform = os.startsWith("Windows") ? "windows-x64" : "linux-x64";
        String name = System.mapLibraryName("luciora-runtime");
        String resource = "/META-INF/luciora/natives/" + platform + "/" + name;
        try (InputStream stream = NativeLibrary.class.getResourceAsStream(resource)) {
            if (stream == null) throw new IOException("Missing " + resource);
            byte[] binary = stream.readAllBytes();
            MessageDigest sha = MessageDigest.getInstance("SHA-256");
            byte[] digest = sha.digest(binary);
            Path dir = cacheRoot.resolve(platform).resolve(HexFormat.of().formatHex(digest));
            Files.createDirectories(dir);
            Path target = dir.resolve(name);
            if (!Files.isRegularFile(target) || !MessageDigest.isEqual(digest, sha.digest(Files.readAllBytes(target)))) {
                Path tmp = Files.createTempFile(dir, name, ".part");
                try {
                    Files.write(tmp, binary);
                    Files.move(tmp, target, StandardCopyOption.REPLACE_EXISTING);
                } finally {
                    Files.deleteIfExists(tmp);
                }
            }
            return target.toRealPath();
        }
    }
}
