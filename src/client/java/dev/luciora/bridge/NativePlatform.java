package dev.luciora.bridge;

import java.nio.file.Path;
import java.util.Locale;

public enum NativePlatform {
    WINDOWS("windows-x86_64", "luciora-scene.dll", "luciora-runtime.dll", "luciora-luisa-rt-adapter.dll", ".dll"),
    LINUX("linux-x86_64", "libluciora-scene.so", "libluciora-runtime.so", "libluciora-luisa-rt-adapter.so", ".so");

    final String id;
    final String library;
    final String runtimeLibrary;
    final String luisaAdapterLibrary;
    final String sharedSuffix;

    NativePlatform(String id, String library, String runtimeLibrary, String luisaAdapterLibrary, String sharedSuffix) {
        this.id = id;
        this.library = library;
        this.runtimeLibrary = runtimeLibrary;
        this.luisaAdapterLibrary = luisaAdapterLibrary;
        this.sharedSuffix = sharedSuffix;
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

    public String sceneLibrary() {
        return library;
    }

    public String runtimeLibrary() {
        return runtimeLibrary;
    }

    public String luisaAdapterLibrary() {
        return luisaAdapterLibrary;
    }

    public String sharedSuffix() {
        return sharedSuffix;
    }

    public static String hostDescription() {
        return System.getProperty("os.name") + "/" + System.getProperty("os.arch");
    }

    public static NativePlatform fromId(String id) {
        for (var platform : values()) {
            if (platform.id.equals(id)) {
                return platform;
            }
        }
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
        if (this == LINUX) {
            return absolute;
        }
        // The Path overload resolves toRealPath and strips the prefix before LoadLibrary.
        if (absolute.startsWith("\\\\?\\")) {
            return absolute;
        }
        return absolute.startsWith("\\\\") ? "\\\\?\\UNC\\" + absolute.substring(2) : "\\\\?\\" + absolute;
    }
}
