package dev.raynium.client.config;

import com.google.gson.JsonParseException;
import com.google.gson.JsonParser;
import dev.raynium.bridge.NativeEnvironment;
import dev.raynium.bridge.NativeLibraryLocator.Availability;
import dev.raynium.bridge.NativePlatform;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.NoSuchFileException;
import java.nio.file.Path;
import java.util.Locale;

public final class GraphicsApiSelection {
    private GraphicsApiSelection() {
    }

    /** Resolve the preference before Minecraft classes are transformed. Vanilla preferences return null. */
    public static NativeEnvironment.Backend read(Path gameDir, String[] arguments, Availability availability) throws IOException {
        for (int i = 0; i < arguments.length; i++) {
            if (arguments[i].equals("--graphicsBackend") && i + 1 < arguments.length)
                return forced(arguments[i + 1], availability);
            if (arguments[i].startsWith("--graphicsBackend="))
                return forced(arguments[i].substring("--graphicsBackend=".length()), availability);
        }

        if (!availability.available())
            return null;

        String prefix = "preferredGraphicsBackend:";
        String value = null;
        String version = "0";
        try (var reader = Files.newBufferedReader(gameDir.resolve("options.txt"))) {
            for (String line; (line = reader.readLine()) != null;) {
                if (line.startsWith(prefix))
                    value = line.substring(prefix.length());
                else if (line.startsWith("version:"))
                    version = line.substring("version:".length());
            }
        } catch (NoSuchFileException ignored) {
            return null;
        }
        if (value == null)
            return null;
        try {
            // OptionsForceDefaultGraphicsApiFix resets older options to vanilla DEFAULT.
            if (Integer.parseInt(version) < 4892)
                return null;
            var backend = decodeOption(value);
            return backend != null && NativePlatform.current().supportsBackend(backend) ? backend : null;
        } catch (NumberFormatException ignored) {
            return null;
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

    private static NativeEnvironment.Backend forced(String value, Availability availability) {
        var backend = decode(value.toLowerCase(Locale.ROOT));
        if (backend != null && !availability.available())
            throw new IllegalStateException("Cannot force --graphicsBackend " + value + " on " + availability.description());
        if (backend != null && !NativePlatform.current().supportsBackend(backend))
            throw new IllegalStateException("Unsupported --graphicsBackend " + value + " on " + NativePlatform.current().id());
        return backend;
    }

    public static NativeEnvironment.Backend decode(String value) {
        return switch (value) {
            case "raynium_d3d12" -> NativeEnvironment.Backend.D3D12;
            case "raynium_vulkan" -> NativeEnvironment.Backend.VULKAN;
            default -> null;
        };
    }
}
