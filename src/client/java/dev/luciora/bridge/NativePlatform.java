package dev.luciora.bridge;

import java.util.List;
import java.util.Locale;

public enum NativePlatform {
    WINDOWS("windows-x86_64", "lucioraruntime.dll", "dxcompiler.dll", NativeBackend.D3D12, NativeBackend.VULKAN),
    LINUX("linux-x86_64", "liblucioraruntime.so", "libdxcompiler.so", NativeBackend.VULKAN);

    final String id;
    final String library;
    final String compiler;
    private final List<NativeBackend> backends;

    NativePlatform(String id, String library, String compiler, NativeBackend... backends) {
        this.id = id;
        this.library = library;
        this.compiler = compiler;
        this.backends = List.of(backends);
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

    public List<NativeBackend> backends() {
        return backends;
    }

    String crt(String configuration) {
        if (this == LINUX) {
            return "gnu";
        }
        return configuration.equals("Debug") ? "MDd" : "MD";
    }
}
