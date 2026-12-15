package dev.luciora.bridge;

import static java.lang.foreign.MemoryLayout.PathElement.groupElement;
import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_INT;

import static dev.luciora.bridge.NativeBindings.DEVICE_INFO;
import static dev.luciora.bridge.NativeBindings.OK;
import static dev.luciora.bridge.NativeBindings.RUNTIME_DESC;
import static dev.luciora.bridge.NativeBindings.field;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.nio.charset.StandardCharsets;

public final class NativeRuntime implements AutoCloseable {
    private final NativeBindings bindings;
    private final NativeBackend backend;
    private MemorySegment handle;

    NativeRuntime(NativeBindings bindings, NativeBackend backend, boolean validation) {
        this.bindings = bindings;
        this.backend = backend;
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment desc = NativeBindings.sized(arena, RUNTIME_DESC);
            desc.set(JAVA_INT, RUNTIME_DESC.byteOffset(groupElement("backend")), backend.id);
            desc.set(JAVA_INT, RUNTIME_DESC.byteOffset(groupElement("flags")), validation ? NativeBindings.VALIDATION : 0);
            MemorySegment out = arena.allocate(ADDRESS);
            if ((int) bindings.create.invokeExact(desc, out) != OK || out.get(ADDRESS, 0).address() == 0) {
                throw new IllegalStateException("lc_create_runtime failed for " + backend);
            }
            handle = out.get(ADDRESS, 0);
        } catch (Throwable failure) {
            throw NativeBindings.propagate(failure);
        }
    }

    public synchronized NativeDeviceInfo deviceInfo() {
        if (handle == null) {
            throw new IllegalStateException("Runtime is closed");
        }
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment info = NativeBindings.sized(arena, DEVICE_INFO);
            if ((int) bindings.queryDevice.invokeExact(handle, info) != OK
                    || field(info, DEVICE_INFO, "struct_size") != DEVICE_INFO.byteSize()
                    || field(info, DEVICE_INFO, "backend") != backend.id) {
                throw new IllegalStateException("Invalid device information for " + backend);
            }
            String name = info.asSlice(DEVICE_INFO.byteOffset(groupElement("device_name")), 256)
                    .getString(0, StandardCharsets.UTF_8);
            return new NativeDeviceInfo(backend, name, field(info, DEVICE_INFO, "vendor_id"),
                    field(info, DEVICE_INFO, "direct_queue_count"), field(info, DEVICE_INFO, "max_texture_2d_dimension"),
                    field(info, DEVICE_INFO, "timestamp_queries") != 0);
        } catch (Throwable failure) {
            throw NativeBindings.propagate(failure);
        }
    }

    @Override
    public synchronized void close() {
        if (handle != null) {
            bindings.release(handle);
            handle = null;
        }
    }
}
