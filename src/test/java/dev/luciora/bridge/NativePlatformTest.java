package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.nio.file.Path;

import org.junit.jupiter.api.Test;

final class NativePlatformTest {
    @Test
    void mapsWindowsX64() {
        NativePlatform platform = NativePlatform.detect("Windows 11", "AMD64");
        assertEquals("windows-x86_64", platform.id);
        assertEquals("luciora-scene.dll", platform.library);
        assertEquals("luciora-runtime.dll", platform.runtimeLibrary());
        assertEquals("MDd", platform.crt("Debug"));
        assertEquals("MD", platform.crt("Release"));
    }

    @Test
    void mapsLinuxX64() {
        NativePlatform platform = NativePlatform.detect("Linux", "x86_64");
        assertEquals("linux-x86_64", platform.id);
        assertEquals("libluciora-scene.so", platform.library);
        assertEquals("libluciora-runtime.so", platform.runtimeLibrary());
        assertEquals("gnu", platform.crt("Debug"));
    }

    @Test
    void rejectsUnsupportedHosts() {
        assertThrows(UnsupportedOperationException.class, () -> NativePlatform.detect("Linux", "arm64"));
        assertThrows(UnsupportedOperationException.class, () -> NativePlatform.detect("Darwin", "amd64"));
        assertThrows(UnsupportedOperationException.class, () -> NativePlatform.detect("Windows 11", "x86"));
    }

    @Test
    void formatsLibraryLookupPathsForPlatform() {
        Path sample = Path.of("deep", "luciora-scene.dll");
        String windows = NativePlatform.WINDOWS.libraryLookupPath(sample);
        assertTrue(windows.startsWith("\\\\?\\"));
        String linux = NativePlatform.LINUX.libraryLookupPath(sample);
        assertFalse(linux.startsWith("\\\\?\\"));
    }
}
