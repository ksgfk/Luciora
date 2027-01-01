package dev.luciora.bridge;

/** Stable luciora_backend values. The native descriptor is zero-initialized for Vulkan. */
public enum GraphicsBackend {
    VULKAN(0, "Vulkan"), D3D12(1, "D3D12");

    final int nativeId;
    private final String displayName;

    GraphicsBackend(int nativeId, String displayName) {
        this.nativeId = nativeId;
        this.displayName = displayName;
    }

    public String displayName() { return displayName; }
    public boolean usesDxgi() { return this == D3D12; }
}
