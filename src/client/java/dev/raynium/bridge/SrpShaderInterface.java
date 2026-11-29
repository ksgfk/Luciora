package dev.raynium.bridge;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;

/** Active interface of one baked variant on the selected GPU backend. */
public record SrpShaderInterface(int stages, List<Vertex> vertices, List<Binding> bindings, List<Push> constants, boolean d3d12DrawBases) {
    public record Vertex(String semantic, int index, int component, int width) {}
    public record Binding(String name, int group, int slot, int kind, int count) {}
    public record Push(int id, int bytes) {}
    record Key(String shader, String mode, long mask, String variant, NativeEnvironment.Backend backend) {}

    static SrpShaderInterface read(byte[] bytes, Key key) {
        var header = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
        if (header.remaining() < 80 || header.getInt(4) != 2)
            throw invalid();
        var names = NativeShaderPack.section(header, 32);
        var shaders = NativeShaderPack.section(header, 40);
        var passes = NativeShaderPack.section(header, 48);
        var families = NativeShaderPack.section(header, 56);
        while (shaders.hasRemaining()) {
            int name = shaders.getInt(), first = shaders.getInt(), count = shaders.getInt(), tags = shaders.getInt();
            if (!matches(names, name, key.shader())) {
                skip(shaders, Math.multiplyExact(tags, 8));
                continue;
            }
            if (tags < 0 || tags > shaders.remaining() / 8)
                throw invalid();
            boolean drawBases = false;
            for (int i = 0; i < tags; ++i) {
                int tag = shaders.getInt(), value = shaders.getInt();
                if (matches(names, tag, "raynium:draw_bases") && matches(names, value, "d3d12"))
                    drawBases = true;
            }
            if (first < 0 || count < 0 || (long)first + count > passes.limit() / 24)
                throw invalid();
            for (int i = first; i < first + count; ++i) {
                int at = i * 24;
                if (passes.getLong(at + 16) != key.mask() || !matches(names, passes.getInt(at), key.mode()))
                    continue;
                int family = passes.getInt(at + 8);
                if (family < 0)
                    throw invalid();
                for (int j = 0; j < family; ++j)
                    skip(families, families.getInt());
                int size = families.getInt();
                return readFamily(families.slice(families.position(), size).order(ByteOrder.LITTLE_ENDIAN), key, drawBases);
            }
            break;
        }
        throw new IllegalArgumentException("Missing shader pass " + key);
    }

    private static SrpShaderInterface readFamily(ByteBuffer data, Key key, boolean drawBases) {
        if (data.getInt() != 0x4c535252 || data.getInt() != 1 || data.getInt() != 3)
            throw invalid();
        var slots = new HashMap<Long, Binding>();
        var pushes = new HashMap<Integer, Push>();
        for (int groups = count(data); groups > 0; --groups) {
            skip(data, data.getInt());
            int group = data.getInt();
            for (int n = count(data); n > 0; --n) {
                String name = string(data);
                int id = data.getInt(), kind = data.getInt(), length = data.getInt();
                skip(data, 4);
                optional(data, 16);
                optional(data, 12);
                if (flag(data)) {
                    skip(data, 32);
                    optional(data, 4);
                    skip(data, 16);
                    flag(data);
                }
                optional(data, 4);
                skip(data, 4);
                if (slots.put(slot(group, id), new Binding(name, group, id, kind, length)) != null)
                    throw invalid();
            }
        }
        for (int n = count(data); n > 0; --n) {
            skip(data, data.getInt());
            int id = data.getInt(), size = data.getInt();
            skip(data, 4);
            optional(data, 8);
            optional(data, 4);
            optional(data, 4);
            if (pushes.put(id, new Push(id, size)) != null)
                throw invalid();
        }
        for (int n = count(data); n > 0; --n) {
            skip(data, data.getInt());
            optional(data, 4);
            skip(data, 32);
            optional(data, 4);
            skip(data, 12);
            flag(data);
        }
        for (int n = count(data); n > 0; --n) {
            String variant = string(data);
            for (int lane = 0; lane < 2; ++lane) {
                if (!flag(data))
                    continue;
                boolean selected = key.variant().equals(variant) && (lane == 0) == (key.backend() == NativeEnvironment.Backend.D3D12);
                int stages = data.getInt();
                var vertices = new ArrayList<Vertex>();
                for (int i = count(data); i > 0; --i) {
                    String semantic = string(data);
                    int index = data.getInt();
                    skip(data, 4);
                    int component = data.getInt(), width = data.getInt();
                    if (selected)
                        vertices.add(new Vertex(semantic, index, component, width));
                }
                var bindings = new ArrayList<Binding>();
                for (int i = count(data); i > 0; --i) {
                    var bound = slots.get(slot(data.getInt(), data.getInt()));
                    if (bound == null)
                        throw invalid();
                    if (selected)
                        bindings.add(bound);
                }
                var constants = new ArrayList<Push>();
                for (int i = count(data); i > 0; --i) {
                    var push = pushes.get(data.getInt());
                    if (push == null)
                        throw invalid();
                    if (selected)
                        constants.add(push);
                }
                if (selected)
                    return new SrpShaderInterface(stages, List.copyOf(vertices), List.copyOf(bindings), List.copyOf(constants), lane == 0 && drawBases);
            }
        }
        throw new MissingVariant(key);
    }

    public static final class MissingVariant extends IllegalArgumentException {
        private MissingVariant(Key key) {
            super("Missing shader variant " + key);
        }
    }

    private static long slot(int group, int id) {
        return (long)group << 32 | Integer.toUnsignedLong(id);
    }
    private static int count(ByteBuffer data) {
        int n = data.getInt();
        if (n < 0 || n > data.remaining())
            throw invalid();
        return n;
    }
    private static boolean flag(ByteBuffer data) {
        byte value = data.get();
        if (value != 0 && value != 1)
            throw invalid();
        return value == 1;
    }
    private static void optional(ByteBuffer data, int size) {
        if (flag(data))
            skip(data, size);
    }
    private static void skip(ByteBuffer data, int n) {
        if (n < 0 || n > data.remaining())
            throw invalid();
        data.position(data.position() + n);
    }
    private static String string(ByteBuffer data) {
        int n = data.getInt(), at = data.position();
        skip(data, n);
        return new String(data.array(), data.arrayOffset() + at, n, StandardCharsets.UTF_8);
    }
    static boolean matches(ByteBuffer names, int offset, String value) {
        byte[] utf8 = value.getBytes(StandardCharsets.UTF_8);
        if (offset < 0 || offset >= names.limit() || (offset > 0 && names.get(offset - 1) != 0))
            throw invalid();
        if (utf8.length >= names.limit() - offset || names.get(offset + utf8.length) != 0)
            return false;
        for (int i = 0; i < utf8.length; ++i)
            if (names.get(offset + i) != utf8[i])
                return false;
        return true;
    }
    private static IllegalArgumentException invalid() {
        return new IllegalArgumentException("Invalid RNSP shader interface");
    }
}
