package dev.luciora.bridge;

import java.nio.file.Path;

/** Runs with only the production JAR and test classes on the class path. */
final class NativeLibraryProbe {
    private NativeLibraryProbe() {}

    public static void main(String[] args) throws Exception {
        if (System.getProperty("luciora.runtime") != null) throw new AssertionError("Unexpected runtime override");
        try (var bridge = new RuntimeBridge(Path.of(args[0]))) {
            bridge.destroySurface(0);
        }
    }
}
