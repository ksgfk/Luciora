package dev.luciora.client.config;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import dev.luciora.bridge.NativeLibraryLocator.Availability;
import dev.luciora.bridge.NativePlatform;
import dev.luciora.client.rhi.NativeEnvironment;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;

import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

final class GraphicsApiSelectionTest {
    private static final Availability AVAILABLE = new Availability(true, "Windows/amd64");

    @TempDir
    Path game;

    @Test
    void readsSavedChoiceAndRespectsVersionCutoffAndCliOverrides() throws IOException {
        var options = game.resolve("options.txt");
        String[] noArgs = {};
        assertEquals(GraphicsApiSelection.Selection.UNSPECIFIED, GraphicsApiSelection.resolve(game, noArgs, AVAILABLE, NativePlatform.WINDOWS));
        assertNull(GraphicsApiSelection.read(game, noArgs, AVAILABLE));

        Files.writeString(options, "version:5121\npreferredGraphicsBackend:\"luciora_vulkan\"\n");
        var vulkan = GraphicsApiSelection.resolve(game, noArgs, AVAILABLE, NativePlatform.WINDOWS);
        assertEquals(GraphicsApiSelection.Source.OPTIONS_LUCIORA, vulkan.source());
        assertEquals(NativeEnvironment.Backend.VULKAN, vulkan.backend());

        for (String vanilla : new String[]{"default", "opengl", "vulkan"}) {
            var forced = GraphicsApiSelection.resolve(game, new String[]{"--graphicsBackend", vanilla}, AVAILABLE, NativePlatform.WINDOWS);
            assertEquals(GraphicsApiSelection.Source.CLI_VANILLA, forced.source());
            assertNull(forced.backend());
        }

        Files.writeString(options, "version:5121\npreferredGraphicsBackend:\"opengl\"\n");
        assertEquals(GraphicsApiSelection.Source.OPTIONS_VANILLA, GraphicsApiSelection.resolve(game, noArgs, AVAILABLE, NativePlatform.WINDOWS).source());

        String[] d3dArgs = {"--graphicsBackend", "LUCIORA_D3D12"};
        Files.writeString(options, "version:5121\npreferredGraphicsBackend:\"luciora_d3d12\"\n");
        var winCli = GraphicsApiSelection.resolve(game, d3dArgs, AVAILABLE, NativePlatform.WINDOWS);
        assertEquals(GraphicsApiSelection.Source.CLI_LUCIORA, winCli.source());
        assertEquals(NativeEnvironment.Backend.D3D12, winCli.backend());
        assertEquals(NativeEnvironment.Backend.D3D12, GraphicsApiSelection.resolve(game, noArgs, AVAILABLE, NativePlatform.WINDOWS).backend());

        assertThrows(IllegalStateException.class, () -> GraphicsApiSelection.resolve(game, d3dArgs, AVAILABLE, NativePlatform.LINUX));
        assertEquals(GraphicsApiSelection.Source.OPTIONS_VANILLA, GraphicsApiSelection.resolve(game, noArgs, AVAILABLE, NativePlatform.LINUX).source());

        // OptionsForceDefaultGraphicsApiFix runs on options versions < 5117 in MC 26.4.1.
        Files.writeString(options, "version:5116\npreferredGraphicsBackend:\"luciora_d3d12\"\n");
        assertEquals(GraphicsApiSelection.Source.OPTIONS_VANILLA, GraphicsApiSelection.resolve(game, noArgs, AVAILABLE, NativePlatform.WINDOWS).source());

        // Missing preferredGraphicsBackend stays UNSPECIFIED (e.g. fresh probe fixture).
        Files.writeString(options, "version:5121\nenableVsync:false\n");
        assertEquals(GraphicsApiSelection.Selection.UNSPECIFIED, GraphicsApiSelection.resolve(game, noArgs, AVAILABLE, NativePlatform.WINDOWS));
    }

    @Test
    void unavailablePayloadIgnoresCopiedPreferenceButRejectsExplicitLuciora() throws IOException {
        var unavailable = new Availability(false, "Linux/aarch64: unsupported JVM");
        Files.writeString(game.resolve("options.txt"), "version:5121\npreferredGraphicsBackend:\"luciora_vulkan\"\n");
        assertNull(GraphicsApiSelection.read(game, new String[0], unavailable));
        assertNull(GraphicsApiSelection.read(game, new String[]{"--graphicsBackend", "VULKAN"}, unavailable));
        for (String[] args : new String[][]{{"--graphicsBackend=LUCIORA_VULKAN"}, {"--graphicsBackend", "LUCIORA_D3D12"}}) {
            var error = assertThrows(IllegalStateException.class, () -> GraphicsApiSelection.read(game, args, unavailable));
            assertTrue(error.getMessage().contains("Linux/aarch64"));
            assertTrue(error.getMessage().contains("LUCIORA_"));
        }
    }
}
