package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;

import java.nio.file.Path;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.condition.EnabledOnOs;
import org.junit.jupiter.api.condition.OS;

@EnabledOnOs(OS.WINDOWS)
class NativeLibraryPathTest {
    @Test
    void normalizesAbsoluteDrivePathsBeforeAddingExtendedPrefix() {
        assertEquals("\\\\?\\C:\\game folder\\native\\lucioraruntime.dll",
                     NativePlatform.current().libraryLookupPath(Path.of("C:\\game folder\\cache\\..\\native\\lucioraruntime.dll")));
    }

    @Test
    void preservesUncAndAlreadyExtendedPaths() {
        assertEquals("\\\\?\\UNC\\server\\share\\lucioraruntime.dll",
                     NativePlatform.current().libraryLookupPath(Path.of("\\\\server\\share\\lucioraruntime.dll")));
        assertEquals("\\\\?\\C:\\game\\lucioraruntime.dll",
                     NativePlatform.current().libraryLookupPath(Path.of("\\\\?\\C:\\game\\lucioraruntime.dll")));
    }
}
