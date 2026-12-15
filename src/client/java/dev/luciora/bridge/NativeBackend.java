package dev.luciora.bridge;

public enum NativeBackend {
    D3D12(1),
    VULKAN(2);

    final int id;

    NativeBackend(int id) {
        this.id = id;
    }
}
