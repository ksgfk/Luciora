package dev.luciora.client.rhi;

import java.io.IOException;
import java.io.InputStream;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.ref.Reference;
import java.util.List;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ConcurrentMap;

/**
 * Immutable, shared CPU asset. Native entry points borrow its storage for the duration of each call.
 */
public final class NativeProgram {
    public record Stages(byte[] vertex, byte[] pixel, byte[] local) {
    }

    public static final int MAX_SIZE = 64 << 20;
    private final MemorySegment bytes;
    private final ConcurrentMap<ProgramInterface.Key, ProgramInterface.Reflection> interfaces = new ConcurrentHashMap<>();

    public ProgramInterface shaderInterface(String shader, String mode, long mask, String variant, NativeEnvironment.Backend backend) {
        return reflection(shader, mode, mask, variant, backend).layout();
    }

    ProgramInterface.Reflection reflection(String shader, String mode, long mask, String variant, NativeEnvironment.Backend backend) {
        var pass = new ProgramInterface.Key(shader, mode, mask, variant, backend);
        return interfaces.computeIfAbsent(pass, key -> NativeEnvironment.reflect(api -> ProgramInterface.read(api, this, key)));
    }

    private NativeProgram(byte[] bytes) {
        var storage = Arena.ofAuto().allocate(bytes.length, 8);
        MemorySegment.copy(bytes, 0, storage, ValueLayout.JAVA_BYTE, 0, bytes.length);
        this.bytes = storage.asReadOnly();
    }

    public static NativeProgram fromBytes(byte[] bytes) {
        if (bytes.length == 0 || bytes.length > MAX_SIZE)
            throw new IllegalArgumentException("Invalid shader pack size");
        return new NativeProgram(bytes);
    }

    public static NativeProgram read(InputStream input) throws IOException {
        return fromBytes(input.readNBytes(MAX_SIZE + 1));
    }

    public byte[] bytes() {
        return bytes.toArray(ValueLayout.JAVA_BYTE);
    }

    static NativeProgram compile(NativeBindings api, String id, NativeEnvironment.Backend backend, List<Stages> pairs) {
        if (pairs.isEmpty() || pairs.size() > 2)
            throw new IllegalArgumentException("Expected one or two shader pairs");
        try (var arena = Arena.ofConfined()) {
            var stages = arena.allocate(48L * pairs.size(), 8);
            int offset = 0;
            for (var pair : pairs) {
                for (byte[] code : new byte[][]{pair.vertex(), pair.pixel(), pair.local()}) {
                    if (code != null) {
                        stages.set(ValueLayout.ADDRESS, offset, arena.allocateFrom(ValueLayout.JAVA_BYTE, code));
                        stages.set(ValueLayout.JAVA_LONG, offset + 8, code.length);
                    }
                    offset += 16;
                }
            }
            var desc = arena.allocate(48, 8);
            desc.set(ValueLayout.JAVA_INT, 0, 48);
            desc.set(ValueLayout.JAVA_INT, 4, backend.nativeValue());
            desc.set(ValueLayout.ADDRESS, 8, arena.allocateFrom(id));
            desc.set(ValueLayout.ADDRESS, 16, stages);
            desc.set(ValueLayout.JAVA_INT, 24, pairs.size());
            NativeBindings.checkStatus("luciora_gpu_compile_program", (int) api.compileProgram.invokeExact(desc));
            var output = desc.asSlice(32, 16);
            try {
                long size = output.get(ValueLayout.JAVA_LONG, 8);
                if (size < 1 || size > MAX_SIZE)
                    throw new IllegalArgumentException("Invalid native program size");
                return fromBytes(output.get(ValueLayout.ADDRESS, 0).reinterpret(size).toArray(ValueLayout.JAVA_BYTE));
            } finally {
                api.releaseProgram.invokeExact(output);
            }
        } catch (RuntimeException | Error failure) {
            throw failure;
        } catch (Throwable failure) {
            throw new IllegalStateException("Cannot compile " + id, failure);
        }
    }

    public int size() {
        return Math.toIntExact(bytes.byteSize());
    }

    MemorySegment borrow(Arena arena) {
        // FFM stores only the address in a descriptor. Pin the shared allocation
        // until that descriptor's confined arena closes, including exception paths.
        return bytes.reinterpret(arena, ignored -> Reference.reachabilityFence(bytes)).asReadOnly();
    }
}
