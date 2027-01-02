package dev.luciora.config;

import dev.luciora.bridge.GraphicsBackend;

public enum BackendOption {
    VANILLA(null),
    VULKAN(GraphicsBackend.VULKAN),
    D3D12(GraphicsBackend.D3D12);

    private final GraphicsBackend runtime;

    BackendOption(GraphicsBackend runtime) {
        this.runtime = runtime;
    }

    public boolean isLuciora() { return runtime != null; }
    public GraphicsBackend runtime() { return runtime; }
    public boolean usesDxgi() { return runtime != null && runtime.usesDxgi(); }
    public String displayName() { return runtime == null ? "Vanilla" : runtime.displayName(); }
    public String label() { return runtime == null ? "Vanilla" : "Luciora " + runtime.displayName(); }
}
