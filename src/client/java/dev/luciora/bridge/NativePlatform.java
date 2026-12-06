package dev.luciora.bridge;

import java.nio.file.Path;
import java.util.List;
import java.util.Locale;
import java.util.Optional;

public enum NativePlatform {
    WINDOWS_X64("windows-x86_64", "lucioraruntime.dll", "dxcompiler.dll", null, List.of(NativeEnvironment.Backend.D3D12, NativeEnvironment.Backend.VULKAN)),
    LINUX_X64("linux-x86_64", "liblucioraruntime.so", "libdxcompiler.so", "radray_shader_worker", List.of(NativeEnvironment.Backend.VULKAN));

    private final String id, runtimeLibrary, compilerLibrary;
    private final String compilerWorker;
    private final List<NativeEnvironment.Backend> backends;

    NativePlatform(String id, String runtimeLibrary, String compilerLibrary, String compilerWorker, List<NativeEnvironment.Backend> backends) {
        this.id = id;
        this.runtimeLibrary = runtimeLibrary;
        this.compilerLibrary = compilerLibrary;
        this.compilerWorker = compilerWorker;
        this.backends = backends;
    }
    public static Optional<NativePlatform> detect(String osName, String osArch) {
        if (!osArch.equalsIgnoreCase("amd64") && !osArch.equalsIgnoreCase("x86_64"))
            return Optional.empty();
        var os = osName.toLowerCase(Locale.ROOT);
        if (os.startsWith("windows"))
            return Optional.of(WINDOWS_X64);
        if (os.startsWith("linux"))
            return Optional.of(LINUX_X64);
        return Optional.empty();
    }
    public static NativePlatform current() {
        return detect(System.getProperty("os.name"), System.getProperty("os.arch"))
            .orElseThrow(() -> new IllegalStateException("Unsupported Luciora native host " + hostDescription()));
    }
    static String hostDescription() {
        return System.getProperty("os.name") + "/" + System.getProperty("os.arch");
    }
    static NativePlatform fromId(String id) {
        for (var platform : values())
            if (platform.id.equals(id))
                return platform;
        throw new IllegalArgumentException("Unsupported native platform " + id);
    }
    public String id() {
        return id;
    }
    public String runtimeLibrary() {
        return runtimeLibrary;
    }
    public String compilerLibrary() {
        return compilerLibrary;
    }
    public Optional<String> compilerWorker() {
        return Optional.ofNullable(compilerWorker);
    }
    public List<NativeEnvironment.Backend> supportedBackends() {
        return backends;
    }
    public boolean supportsBackend(NativeEnvironment.Backend backend) {
        return backends.contains(backend);
    }
    boolean validCrt(String configuration, String crt) {
        return switch (configuration) {
            case "Debug" -> crt.equals(this == WINDOWS_X64 ? "MDd" : "gnu");
            case "Release" -> crt.equals(this == WINDOWS_X64 ? "MD" : "gnu");
            default -> false;
        };
    }
    int expectedAbiFlags(boolean dirty) {
        return 4 | (dirty ? 1 : 0);
    }

    public String libraryLookupPath(Path path) {
        String absolute = path.toAbsolutePath().normalize().toString();
        if (this == LINUX_X64)
            return absolute;
        // The Path overload resolves toRealPath and strips the prefix before LoadLibrary.
        if (absolute.startsWith("\\\\?\\"))
            return absolute;
        return absolute.startsWith("\\\\")
            ? "\\\\?\\UNC\\" + absolute.substring(2)
            : "\\\\?\\" + absolute;
    }
}
