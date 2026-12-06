package dev.luciora.client.config;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import dev.luciora.bridge.NativeEnvironment;
import dev.luciora.bridge.NativeLibraryLocator.Availability;
import dev.luciora.bridge.NativePlatform;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

class GraphicsApiSelectionTest {
    private static final Availability AVAILABLE = new Availability(true, "Windows/amd64");

    @TempDir
    Path game;

    @Test
    void readsTheSavedChoiceBeforeMinecraftStarts() throws IOException {
        var options = game.resolve("options.txt");
        String[] args = {};
        assertNull(GraphicsApiSelection.read(game, args, AVAILABLE));
        Files.writeString(options, "version:5023\npreferredGraphicsBackend:\"luciora_vulkan\"\n");
        assertEquals(NativeEnvironment.Backend.VULKAN, GraphicsApiSelection.read(game, args, AVAILABLE));
        for (String vanilla : new String[] {"default", "opengl", "vulkan"})
            assertNull(GraphicsApiSelection.read(game, new String[] {"--graphicsBackend", vanilla}, AVAILABLE));
        Files.writeString(options, "version:5023\npreferredGraphicsBackend:\"opengl\"\n");
        assertNull(GraphicsApiSelection.read(game, args, AVAILABLE));
        String[] d3d = {"--graphicsBackend", "LUCIORA_D3D12"};
        Files.writeString(options, "version:5023\npreferredGraphicsBackend:\"luciora_d3d12\"\n");
        if (NativePlatform.current().supportsBackend(NativeEnvironment.Backend.D3D12)) {
            assertEquals(NativeEnvironment.Backend.D3D12, GraphicsApiSelection.read(game, d3d, AVAILABLE));
            assertEquals(NativeEnvironment.Backend.D3D12, GraphicsApiSelection.read(game, args, AVAILABLE));
        } else {
            assertThrows(IllegalStateException.class, () -> GraphicsApiSelection.read(game, d3d, AVAILABLE));
            assertNull(GraphicsApiSelection.read(game, args, AVAILABLE));
        }
        Files.writeString(options, "version:4888\npreferredGraphicsBackend:\"luciora_d3d12\"\n");
        assertNull(GraphicsApiSelection.read(game, args, AVAILABLE));
    }

    @Test
    void unavailablePayloadIgnoresCopiedPreferenceButRejectsExplicitLuciora() throws IOException {
        var unavailable = new Availability(false, "Linux/aarch64: unsupported JVM");
        Files.writeString(game.resolve("options.txt"), "version:5023\npreferredGraphicsBackend:\"luciora_vulkan\"\n");
        assertNull(GraphicsApiSelection.read(game, new String[0], unavailable));
        assertNull(GraphicsApiSelection.read(game, new String[] {"--graphicsBackend", "VULKAN"}, unavailable));
        for (String[] args : new String[][] {{"--graphicsBackend=LUCIORA_VULKAN"}, {"--graphicsBackend", "LUCIORA_D3D12"}}) {
            var error = assertThrows(IllegalStateException.class, () -> GraphicsApiSelection.read(game, args, unavailable));
            assertTrue(error.getMessage().contains("Linux/aarch64"));
            assertTrue(error.getMessage().contains("LUCIORA_"));
        }
    }
}
