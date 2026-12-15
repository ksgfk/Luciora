package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.util.List;

import org.junit.jupiter.api.Test;

final class NativePlatformTest {
    @Test
    void mapsWindowsX64() {
        NativePlatform platform = NativePlatform.detect("Windows 11", "AMD64");
        assertEquals("windows-x86_64", platform.id);
        assertEquals("lucioraruntime.dll", platform.library);
        assertEquals("dxcompiler.dll", platform.compiler);
        assertEquals(List.of(NativeBackend.D3D12, NativeBackend.VULKAN), platform.backends());
        assertEquals("MDd", platform.crt("Debug"));
        assertEquals("MD", platform.crt("Release"));
    }

    @Test
    void mapsLinuxX64() {
        NativePlatform platform = NativePlatform.detect("Linux", "x86_64");
        assertEquals("linux-x86_64", platform.id);
        assertEquals("liblucioraruntime.so", platform.library);
        assertEquals("libdxcompiler.so", platform.compiler);
        assertEquals(List.of(NativeBackend.VULKAN), platform.backends());
        assertEquals("gnu", platform.crt("Debug"));
    }

    @Test
    void rejectsUnsupportedHosts() {
        assertThrows(UnsupportedOperationException.class, () -> NativePlatform.detect("Linux", "arm64"));
        assertThrows(UnsupportedOperationException.class, () -> NativePlatform.detect("Darwin", "amd64"));
        assertThrows(UnsupportedOperationException.class, () -> NativePlatform.detect("Windows 11", "x86"));
    }
}
