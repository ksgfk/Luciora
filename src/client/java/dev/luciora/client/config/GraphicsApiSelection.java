package dev.luciora.client.config;

import com.google.gson.JsonParseException;
import com.google.gson.JsonParser;
import dev.luciora.bridge.NativeLibraryLocator.Availability;
import dev.luciora.bridge.NativePlatform;
import dev.luciora.client.rhi.NativeEnvironment;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.NoSuchFileException;
import java.nio.file.Path;
import java.util.Locale;

/**
 * Resolves Minecraft's PreferredGraphicsApi choice before Minecraft classes are loaded.
 */
public final class GraphicsApiSelection {
    // OptionsForceDefaultGraphicsApiFix in MC 26.4.1 resets preferredGraphicsBackend for versions < 5117.
    static final int MIN_OPTIONS_VERSION = 5117;

    public enum Source {
        UNSPECIFIED,
        CLI_VANILLA,
        CLI_LUCIORA,
        OPTIONS_VANILLA,
        OPTIONS_LUCIORA
    }

    public record Selection(Source source, NativeEnvironment.Backend backend) {
        public static final Selection UNSPECIFIED = new Selection(Source.UNSPECIFIED, null);
        public static final Selection CLI_VANILLA = new Selection(Source.CLI_VANILLA, null);
        public static final Selection OPTIONS_VANILLA = new Selection(Source.OPTIONS_VANILLA, null);
    }

    private GraphicsApiSelection() {
    }

    /**
     * Resolve the Luciora backend preference before Minecraft classes are transformed.
     * Vanilla or unspecified preferences return null.
     */
    public static NativeEnvironment.Backend read(Path gameDir, String[] arguments, Availability availability) throws IOException {
        return resolve(gameDir, arguments, availability).backend();
    }

    public static Selection resolve(Path gameDir, String[] arguments, Availability availability) throws IOException {
        return resolve(gameDir, arguments, availability, availability.available() ? NativePlatform.current() : null);
    }

    static Selection resolve(Path gameDir, String[] arguments, Availability availability, NativePlatform platform) throws IOException {
        if (arguments != null) {
            for (int i = 0; i < arguments.length; i++) {
                if ("--graphicsBackend".equals(arguments[i]) && i + 1 < arguments.length) {
                    return forced(arguments[i + 1], availability, platform);
                }
                if (arguments[i].startsWith("--graphicsBackend=")) {
                    return forced(arguments[i].substring("--graphicsBackend=".length()), availability, platform);
                }
            }
        }

        if (gameDir == null) {
            return Selection.UNSPECIFIED;
        }

        String prefix = "preferredGraphicsBackend:";
        String value = null;
        String version = "0";
        try (var reader = Files.newBufferedReader(gameDir.resolve("options.txt"))) {
            for (String line; (line = reader.readLine()) != null;) {
                if (line.startsWith(prefix)) {
                    value = line.substring(prefix.length());
                } else if (line.startsWith("version:")) {
                    version = line.substring("version:".length());
                }
            }
        } catch (NoSuchFileException ignored) {
            return Selection.UNSPECIFIED;
        }
        if (value == null) {
            return Selection.UNSPECIFIED;
        }
        try {
            if (Integer.parseInt(version) < MIN_OPTIONS_VERSION) {
                return Selection.OPTIONS_VANILLA;
            }
            var backend = decodeOption(value);
            if (backend == null) {
                return Selection.OPTIONS_VANILLA;
            }
            if (!availability.available() || platform == null || !backend.supportedOn(platform)) {
                return Selection.OPTIONS_VANILLA;
            }
            return new Selection(Source.OPTIONS_LUCIORA, backend);
        } catch (NumberFormatException ignored) {
            return Selection.OPTIONS_VANILLA;
        }
    }

    public static NativeEnvironment.Backend decodeOption(String value) {
        try {
            var json = JsonParser.parseString(value);
            return json.isJsonPrimitive() ? decode(json.getAsString()) : null;
        } catch (JsonParseException ignored) {
            return null;
        }
    }

    private static Selection forced(String value, Availability availability, NativePlatform platform) {
        var backend = decode(value.toLowerCase(Locale.ROOT));
        if (backend == null) {
            return Selection.CLI_VANILLA;
        }
        if (!availability.available()) {
            throw new IllegalStateException("Cannot force --graphicsBackend " + value + " on " + availability.description());
        }
        if (platform == null || !backend.supportedOn(platform)) {
            throw new IllegalStateException("Unsupported --graphicsBackend " + value + " on " + (platform == null ? NativePlatform.hostDescription() : platform.id()));
        }
        return new Selection(Source.CLI_LUCIORA, backend);
    }

    public static NativeEnvironment.Backend decode(String value) {
        if (value == null) {
            return null;
        }
        return switch (value) {
            case "luciora_d3d12" -> NativeEnvironment.Backend.D3D12;
            case "luciora_vulkan" -> NativeEnvironment.Backend.VULKAN;
            default -> null;
        };
    }
}
