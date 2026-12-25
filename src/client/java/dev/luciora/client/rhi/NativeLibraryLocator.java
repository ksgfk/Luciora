package dev.luciora.client.rhi;

import com.google.gson.JsonObject;
import dev.luciora.bridge.NativePlatform;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Optional;
import net.fabricmc.loader.api.ModContainer;

public final class NativeLibraryLocator {
    public record Payload(Path libraryPath, NativeManifest manifest, String source) {}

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
            if (findSource().isPresent()) {
                return new Availability(true, host);
            }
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
            if (development.isBlank()) {
                throw new IOException("luciora.rhi.dir is empty");
            }
            sourceDirectory = Path.of(development).toAbsolutePath().normalize();
            source = "development directory " + sourceDirectory;
            if (!Files.isRegularFile(sourceDirectory.resolve(dev.luciora.bridge.NativeLibraryLocator.MANIFEST))) {
                sourceDirectory = dev.luciora.bridge.NativeLibraryLocator.resolveStageSnapshot(sourceDirectory);
            }
            metadata = dev.luciora.bridge.NativeLibraryLocator.readSmallFile(sourceDirectory.resolve(dev.luciora.bridge.NativeLibraryLocator.MANIFEST));
        } else {
            String resourceName = "natives/" + platform.id() + "/" + dev.luciora.bridge.NativeLibraryLocator.MANIFEST;
            Optional<Path> embedded = mod.findPath(resourceName);
            if (embedded.isEmpty()) {
                return Optional.empty();
            }
            Path manifestPath = embedded.get();
            sourceDirectory = manifestPath.getParent();
            source = "Luciora mod JAR";
            Path hashesPath = mod.findPath(dev.luciora.bridge.NativeLibraryLocator.HASHES).orElseThrow(() -> new IOException("Missing " + dev.luciora.bridge.NativeLibraryLocator.HASHES));
            JsonObject hashes = dev.luciora.bridge.NativeManifest.packagedHashes(dev.luciora.bridge.NativeLibraryLocator.readSmallFile(hashesPath));
            String expectedHash = dev.luciora.bridge.NativeManifest.requireHash(dev.luciora.bridge.NativeManifest.requireString(hashes, resourceName), resourceName);
            byte[] wrapperBytes = dev.luciora.bridge.NativeLibraryLocator.readSmallFile(manifestPath);
            JsonObject wrapper = dev.luciora.bridge.NativeManifest.parsePackagedWrapper(wrapperBytes, expectedHash, platform);
            if (!wrapper.has("runtime")) {
                return Optional.empty();
            }
            verifyPackagedRhiLicenses(hashes);
            metadata = wrapper.getAsJsonObject("runtime").toString().getBytes(StandardCharsets.UTF_8);
        }
        NativeManifest manifest = NativeManifest.parse(metadata);
        if (!manifest.platform().equals(platform.id())) {
            throw new IOException("Native payload " + manifest.platform() + " does not match host " + platform.id());
        }
        for (var entry : manifest.payloadFiles()) {
            Path file = sourceDirectory.resolve(entry.path());
            if (!Files.isRegularFile(file) || Files.size(file) != entry.size()) {
                throw new IOException("Missing or incomplete native payload: " + file);
            }
        }
        return Optional.of(new Source(sourceDirectory, source, manifest, metadata));
    }

    private void verifyPackagedRhiLicenses(JsonObject hashes) throws IOException {
        String prefix = "META-INF/licenses/luciora-native/rhi/";
        int verified = 0;
        for (var entry : hashes.entrySet()) {
            String name = entry.getKey();
            if (!name.startsWith(prefix)) {
                continue;
            }
            Path file = mod.findPath(name).orElseThrow(() -> new IOException("Missing packaged RHI license: " + name));
            if (!dev.luciora.bridge.NativeManifest.sha256(file).equals(entry.getValue().getAsString())) {
                throw new IOException("Packaged RHI license hash mismatch: " + name);
            }
            verified++;
        }
        if (verified == 0) {
            throw new IOException("Missing packaged RHI licenses under " + prefix);
        }
    }

    public Optional<Payload> locate() throws IOException {
        var found = findSource();
        if (found.isEmpty()) {
            return Optional.empty();
        }
        var source = found.get();
        var manifest = source.manifest();
        Path destination = dev.luciora.bridge.NativeLibraryLocator.extractCached(gameDirectory, manifest.platform(), source.directory(), manifest.bridgePayloadFiles(), source.metadata());
        return Optional.of(new Payload(destination.resolve(manifest.library().path()), manifest, source.description()));
    }
}
