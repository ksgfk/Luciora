package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandles;
import java.util.Optional;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.ValueSource;

class NativeBindingsTest {
    @ParameterizedTest
    @ValueSource(ints = {19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 34, 41, NativeManifest.ABI_VERSION - 1, NativeManifest.ABI_VERSION + 1})
    void rejectsIncompatibleDllBeforeLookingUpVersionSpecificExports(int version) {
        try (var arena = Arena.ofConfined()) {
            var versionAddress = Linker.nativeLinker().upcallStub(MethodHandles.constant(int.class, version),
                                                                  FunctionDescriptor.of(ValueLayout.JAVA_INT), arena);
            var failure = assertThrows(IllegalStateException.class, () -> new NativeBindings(name -> {
                                           assertEquals("lc_get_abi_version", name, "Incompatible DLL must not resolve newer ABI symbols");
                                           return Optional.of(versionAddress);
                                       }));
            assertTrue(failure.getMessage().contains("version mismatch: " + version));
        }
    }
}
