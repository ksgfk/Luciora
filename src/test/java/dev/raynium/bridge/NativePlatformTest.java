package dev.raynium.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;

import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.CsvSource;

class NativePlatformTest {
    @ParameterizedTest
    @CsvSource({"Windows 10, amd64, true",
                "Windows 11, x86_64, true",
                "Windows 11, aarch64, false",
                "Windows 11, arm64, false",
                "Windows 10, x86, false",
                "Linux, amd64, true",
                "Linux, aarch64, false",
                "Mac OS X, aarch64, false",
                "Android, x86_64, false"})
    void usesTheJvmPlatform(String os, String arch, boolean expected) {
        assertEquals(expected, NativePlatform.detect(os, arch).isPresent());
    }
}
