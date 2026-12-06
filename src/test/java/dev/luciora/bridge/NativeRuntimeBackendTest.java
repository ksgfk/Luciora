package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import org.junit.jupiter.api.Test;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;

class NativeRuntimeBackendTest {
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void parsesBackendProperty(NativeEnvironment.Backend backend) {
        assertEquals(backend, NativeEnvironment.Backend.fromProperty(backend.propertyValue()));
    }

    @Test
    void rejectsUnknownBackend() {
        var failure = assertThrows(IllegalArgumentException.class,
                                   () -> NativeEnvironment.Backend.fromProperty("invalid"));
        assertTrue(failure.getMessage().contains("luciora.rhi.backend"));
    }
}
