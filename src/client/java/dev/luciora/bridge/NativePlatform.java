package dev.luciora.bridge;

import java.nio.file.Path;
import java.util.List;
import java.util.Locale;
import java.util.stream.Stream;

public enum NativePlatform {
    WINDOWS("windows-x86_64", "luciora-scene.dll", "luciora-runtime.dll"),
    LINUX("linux-x86_64", "libluciora-scene.so", "libluciora-runtime.so");

    final String id;
    final String library;
    final String runtimeLibrary;

    NativePlatform(String id, String library, String runtimeLibrary) {
        this.id = id;
        this.library = library;
        this.runtimeLibrary = runtimeLibrary;
    }

    public static NativePlatform current() {
        return detect(System.getProperty("os.name"), System.getProperty("os.arch"));
    }

    static NativePlatform detect(String name, String architecture) {
        String os = name.toLowerCase(Locale.ROOT);
        String arch = architecture.toLowerCase(Locale.ROOT);
        if (arch.equals("amd64") || arch.equals("x86_64")) {
            if (os.startsWith("windows")) {
                return WINDOWS;
            }
            if (os.equals("linux")) {
                return LINUX;
            }
        }
        throw new UnsupportedOperationException("Unsupported Luciora host " + name + " / " + architecture);
    }

    String crt(String configuration) {
        if (this == LINUX) {
            return "gnu";
        }
        return configuration.equals("Debug") ? "MDd" : "MD";
    }

    public String id() {
        return id;
    }

    public String runtimeLibrary() {
        return runtimeLibrary;
    }

    public List<String> compilerLibraries() {
        // Load the Luisa core shared libraries before the adapter that links against them.
        String adapter = this == WINDOWS ? "luciora-luisa-rt-adapter.dll" : "libluciora-luisa-rt-adapter.so";
        return Stream.concat(
                Stream.of("core", "ast", "runtime", "dsl", "xir", "ext-dxil-builder")
                        .map(name -> this == WINDOWS ? "luisa-" + name + ".dll" : "libluisa-" + name + ".so"),
                Stream.of(adapter)).toList();
    }

    public static String hostDescription() {
        return System.getProperty("os.name") + "/" + System.getProperty("os.arch");
    }

    public static NativePlatform fromId(String id) {
        for (var platform : values())
            if (platform.id.equals(id))
                return platform;
        throw new IllegalArgumentException("Unsupported native platform " + id);
    }

    public boolean validCrt(String configuration, String crt) {
        return switch (configuration) {
            case "Debug" -> crt.equals(this == WINDOWS ? "MDd" : "gnu");
            case "Release" -> crt.equals(this == WINDOWS ? "MD" : "gnu");
            default -> false;
        };
    }

    public int expectedAbiFlags(boolean dirty) {
        return 4 | (dirty ? 1 : 0);
    }

    public String libraryLookupPath(Path path) {
        String absolute = path.toAbsolutePath().normalize().toString();
        if (this == LINUX)
            return absolute;
        // The Path overload resolves toRealPath and strips the prefix before LoadLibrary.
        if (absolute.startsWith("\\\\?\\"))
            return absolute;
        return absolute.startsWith("\\\\") ? "\\\\?\\UNC\\" + absolute.substring(2) : "\\\\?\\" + absolute;
    }
}
