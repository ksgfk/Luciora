package dev.luciora.client.rhi;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.util.ArrayList;
import java.util.List;

/**
 * Active interface of one baked variant on the selected GPU backend.
 */
public record ProgramInterface(int stages, List<Vertex> vertices, List<Binding> bindings, List<Push> constants,
                               boolean d3d12DrawBases) {
    public record Vertex(String semantic, int index, int component, int width) {
    }

    public record Binding(String name, int group, int slot, int kind, int count) {
    }

    public record Push(int id, int bytes) {
    }

    record Key(String shader, String mode, long mask, String variant, NativeEnvironment.Backend backend) {
    }

    private static int number(MemorySegment data, long offset) {
        return data.get(ValueLayout.JAVA_INT, offset);
    }

    private static String name(MemorySegment data, long offset) {
        return data.get(ValueLayout.ADDRESS, offset).reinterpret(number(data, offset + 8) + 1L).getString(0);
    }

    // Cache only offsets. The FFM arena used by a reflection query is closed before the PSO is registered.
    record Reflection(ProgramInterface layout, int pixelLocalOffset, int pixelLocalWordCount) {
        MemorySegment pixelLocalWords(MemorySegment pack) {
            return pack.asSlice(pixelLocalOffset, Integer.BYTES * (long) pixelLocalWordCount, Integer.BYTES);
        }
    }

    static Reflection read(NativeBindings api, NativeProgram pack, Key key) {
        try (Arena arena = Arena.ofConfined()) {
            var query = arena.allocate(136, 8);
            query.set(ValueLayout.JAVA_INT, 0, 136);
            query.set(ValueLayout.JAVA_INT, 4, key.backend().nativeValue());
            query.set(ValueLayout.ADDRESS, 8, pack.borrow(arena));
            query.set(ValueLayout.JAVA_LONG, 16, pack.size());
            query.set(ValueLayout.ADDRESS, 24, arena.allocateFrom(key.shader()));
            query.set(ValueLayout.ADDRESS, 32, arena.allocateFrom(key.mode()));
            query.set(ValueLayout.ADDRESS, 40, arena.allocateFrom(key.variant()));
            query.set(ValueLayout.JAVA_LONG, 48, key.mask());
            if ((int) api.queryShaderInterface.invokeExact(query) != 0)
                throw new IllegalArgumentException("Missing shader pass " + key);
            int flags = number(query, 60);
            if ((flags & 1) != 0)
                throw new MissingVariant(key);
            var vertices = allocate(arena, query, 64, 24);
            var bindings = allocate(arena, query, 80, 32);
            var pushes = allocate(arena, query, 96, 8);
            allocate(arena, query, 112, 1);
            NativeBindings.checkStatus("luciora_gpu_query_shader_interface", (int) api.queryShaderInterface.invokeExact(query));
            var inputs = new ArrayList<Vertex>();
            var resources = new ArrayList<Binding>();
            var constants = new ArrayList<Push>();
            for (long i = 0; i < vertices.byteSize(); i += 24)
                inputs.add(new Vertex(name(vertices, i), number(vertices, i + 12), number(vertices, i + 16), number(vertices, i + 20)));
            for (long i = 0; i < bindings.byteSize(); i += 32)
                resources.add(new Binding(name(bindings, i), number(bindings, i + 12), number(bindings, i + 16), number(bindings, i + 20), number(bindings, i + 24)));
            for (long i = 0; i < pushes.byteSize(); i += 8)
                constants.add(new Push(number(pushes, i), number(pushes, i + 4)));
            var layout = new ProgramInterface(number(query, 56), List.copyOf(inputs), List.copyOf(resources), List.copyOf(constants), (flags & 2) != 0);
            return new Reflection(layout, number(query, 128), number(query, 132));
        } catch (RuntimeException | Error failure) {
            throw failure;
        } catch (Throwable failure) {
            throw new IllegalStateException("Cannot query shader interface", failure);
        }
    }

    private static MemorySegment allocate(Arena arena, MemorySegment query, long offset, long stride) {
        int count = number(query, offset + 4);
        var output = arena.allocate(count * stride, 8);
        query.set(ValueLayout.JAVA_INT, offset, count);
        query.set(ValueLayout.ADDRESS, offset + 8, output);
        return output;
    }

    public static final class MissingVariant extends IllegalArgumentException {
        private MissingVariant(Key key) {
            super("Missing shader variant " + key);
        }
    }
}
