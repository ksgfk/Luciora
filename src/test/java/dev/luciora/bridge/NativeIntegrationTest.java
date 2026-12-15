package dev.luciora.bridge;

import static java.lang.foreign.MemorySegment.NULL;
import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_INT;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;

import org.junit.jupiter.api.AfterAll;
import org.junit.jupiter.api.BeforeAll;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.Test;

@Tag("native")
final class NativeIntegrationTest {
    private static final int FAILED = 1;
    private static NativeBindings bindings;

    @BeforeAll
    static void loadLibrary() throws IOException {
        bindings = NativeBindings.load(NativePlatform.current()).orElseThrow();
    }

    @AfterAll
    static void unloadLibrary() throws IOException {
        if (bindings != null) {
            bindings.close();
        }
    }

    @Test
    void reportsExactAbi() throws Throwable {
        try (Arena arena = Arena.ofConfined()) {
            assertEquals(1, (int) bindings.getAbiVersion.invokeExact());
            MemorySegment info = NativeBindings.sized(arena, NativeBindings.ABI_INFO);
            assertEquals(0, (int) bindings.queryAbi.invokeExact(info));
            assertEquals(16, info.get(JAVA_INT, 0));
            assertEquals(1, info.get(JAVA_INT, 4));
            assertEquals(12, info.get(JAVA_INT, 8));
            assertEquals(280, info.get(JAVA_INT, 12));
        }
    }

    @Test
    void rejectsInvalidInputsAndClearsOutput() throws Throwable {
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment desc = arena.allocate(NativeBindings.RUNTIME_DESC);
            MemorySegment out = arena.allocate(ADDRESS);
            out.set(ADDRESS, 0, desc);
            assertEquals(FAILED, (int) bindings.queryAbi.invokeExact(NULL));
            assertEquals(FAILED, (int) bindings.queryAbi.invokeExact(arena.allocate(NativeBindings.ABI_INFO)));
            assertEquals(FAILED, (int) bindings.create.invokeExact(NULL, out));
            assertEquals(0, out.get(ADDRESS, 0).address());
            assertEquals(FAILED, (int) bindings.create.invokeExact(desc, NULL));
            assertEquals(FAILED, (int) bindings.create.invokeExact(desc, out));
            desc.set(JAVA_INT, 0, 12);
            desc.set(JAVA_INT, 4, 99);
            assertEquals(FAILED, (int) bindings.create.invokeExact(desc, out));
            desc.set(JAVA_INT, 4, NativeBackend.VULKAN.id);
            desc.set(JAVA_INT, 8, 2);
            assertEquals(FAILED, (int) bindings.create.invokeExact(desc, out));
            assertEquals(0, out.get(ADDRESS, 0).address());
            assertEquals(FAILED, (int) bindings.queryDevice.invokeExact(NULL, NULL));
            bindings.destroy.invokeExact(NULL);
        }
    }

    @Test
    void rejectsWrongDeviceRecordSizeOnLiveHandle() throws Throwable {
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment desc = NativeBindings.sized(arena, NativeBindings.RUNTIME_DESC);
            desc.set(JAVA_INT, 4, NativeBackend.VULKAN.id);
            MemorySegment out = arena.allocate(ADDRESS);
            assertEquals(0, (int) bindings.create.invokeExact(desc, out));
            MemorySegment runtime = out.get(ADDRESS, 0);
            try {
                assertEquals(FAILED, (int) bindings.queryDevice.invokeExact(runtime, NULL));
                MemorySegment info = arena.allocate(NativeBindings.DEVICE_INFO);
                assertEquals(FAILED, (int) bindings.queryDevice.invokeExact(runtime, info));
                assertEquals(0, info.get(JAVA_INT, 0));
            } finally {
                bindings.destroy.invokeExact(runtime);
            }
        }
    }

    @Test
    void probesAllHostBackends() {
        for (NativeBackend backend : NativePlatform.current().backends()) {
            NativeRuntime runtime = bindings.createRuntime(backend, false);
            try (runtime) {
                NativeDeviceInfo device = runtime.deviceInfo();
                System.out.println(device);
                assertEquals(backend, device.backend());
                assertFalse(device.name().isBlank());
                assertTrue(device.directQueueCount() > 0);
                assertTrue(device.maxTexture2dDimension() > 0);
                assertThrows(IllegalStateException.class, bindings::close);
            }
            runtime.close();
            assertThrows(IllegalStateException.class, runtime::deviceInfo);
        }
    }

    @Test
    void keepsVulkanAliveUntilLastDeviceCloses() {
        try (NativeRuntime first = bindings.createRuntime(NativeBackend.VULKAN, true);
                NativeRuntime second = bindings.createRuntime(NativeBackend.VULKAN, false)) {
            String name = first.deviceInfo().name();
            first.close();
            assertEquals(name, second.deviceInfo().name());
        }
    }
}
