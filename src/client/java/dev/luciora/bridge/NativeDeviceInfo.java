package dev.luciora.bridge;

public record NativeDeviceInfo(NativeBackend backend, String name, int vendorId,
                               int directQueueCount, int maxTexture2dDimension, boolean timestampQueries) {
}
