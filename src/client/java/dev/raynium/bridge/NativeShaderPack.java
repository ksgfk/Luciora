package dev.raynium.bridge;

import java.io.IOException;
import java.io.InputStream;
import java.io.UncheckedIOException;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.FileSystemException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ConcurrentMap;
import java.util.zip.CRC32;
/** Immutable CPU asset; native creation borrows a temporary copy for one call. */
public final class NativeShaderPack {
    public static final String DEFAULT_SRP = "assets/raynium/raynium/shaders/default.rnsp";

    static NativeShaderPack builtinSrp() {
        try (var in = Objects.requireNonNull(NativeShaderPack.class.getResourceAsStream("/" + DEFAULT_SRP))) {
            return readSrp(in);
        } catch (IOException error) {
            throw new UncheckedIOException("Reading " + DEFAULT_SRP, error);
        }
    }

    private static final class PlatformHeader {
        static final String SOURCE = load();
        private static String load() {
            try (var input = NativeShaderPack.class.getResourceAsStream("/assets/radray/raynium/shaders/core/platform.hlsli")) {
                if (input == null)
                    throw new IllegalStateException("Missing packaged RadRay platform header");
                return new String(input.readAllBytes(), StandardCharsets.UTF_8);
            } catch (IOException failure) {
                throw new UncheckedIOException(failure);
            }
        }
    }

    public static String platformHeader() {
        return PlatformHeader.SOURCE;
    }

    public static final int MAX_SIZE = 64 << 20;
    public static final long TOOLCHAIN_IDENTITY = 0x1090217L;
    private final byte[] bytes;
    private record WorldKey(String shader, long mask) {}
    private final ConcurrentMap<WorldKey, Boolean> urpModes = new ConcurrentHashMap<>();
    private final ConcurrentMap<SrpShaderInterface.Key, SrpShaderInterface> interfaces = new ConcurrentHashMap<>();

    public SrpShaderInterface shaderInterface(String shader, String mode, long mask, String variant, NativeEnvironment.Backend backend) {
        return interfaces.computeIfAbsent(new SrpShaderInterface.Key(shader, mode, mask, variant, backend), key -> SrpShaderInterface.read(bytes, key));
    }

    public boolean hasUrpForward(String shader, long mask) {
        return urpModes.computeIfAbsent(new WorldKey(shader, mask), key -> {
            var header = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
            var names = section(header, 32);
            var shaders = section(header, 40);
            var passes = section(header, 48);
            while (shaders.hasRemaining()) {
                int id = shaders.getInt(), first = shaders.getInt(), count = shaders.getInt(), tags = shaders.getInt();
                if (tags < 0 || tags > shaders.remaining() / 8)
                    throw new IllegalArgumentException("Invalid shader tags");
                shaders.position(shaders.position() + tags * 8);
                if (!SrpShaderInterface.matches(names, id, key.shader()))
                    continue;
                if (first < 0 || count < 0 || (long)first + count > passes.limit() / 24)
                    throw new IllegalArgumentException("Invalid shader passes");
                for (int i = first; i < first + count; ++i) {
                    int at = i * 24;
                    if (passes.getLong(at + 16) == key.mask() && SrpShaderInterface.matches(names, passes.getInt(at), "raynium:urp_forward"))
                        return true;
                }
                return false;
            }
            return false;
        });
    }

    private NativeShaderPack(byte[] bytes) {
        this.bytes = bytes;
    }

    public static NativeShaderPack fromBytes(byte[] bytes) {
        if (bytes.length == 0 || bytes.length > MAX_SIZE)
            throw new IllegalArgumentException("Invalid shader pack size");
        return new NativeShaderPack(bytes.clone());
    }

    public static NativeShaderPack read(InputStream input) throws IOException {
        byte[] bytes = input.readNBytes(MAX_SIZE + 1);
        if (bytes.length == 0 || bytes.length > MAX_SIZE)
            throw new IOException("Invalid shader pack size");
        return new NativeShaderPack(bytes);
    }

    static NativeShaderPack compile(NativeBindings bindings, String descriptor, Map<String, byte[]> sources, List<Path> includeDirs, Path target) throws IOException {
        Path destination = target.toAbsolutePath().normalize();
        Files.createDirectories(destination.getParent());
        Path scratch = Files.createTempDirectory(destination.getParent(), ".compile-");
        Path core = scratch.resolve("core");
        Path header = core.resolve("platform.hlsli");
        Path temp = scratch.resolve("program.rnsp");
        try (Arena arena = Arena.ofConfined()) {
            Files.createDirectory(core);
            Files.writeString(header, platformHeader(), StandardCharsets.UTF_8);
            var args = arena.allocate(48, 8);
            var input = arena.allocate(24L * sources.size(), 8);
            var includes = arena.allocate(ValueLayout.ADDRESS, includeDirs.size() + 1);
            args.set(ValueLayout.JAVA_INT, 0, 48);
            args.set(ValueLayout.JAVA_INT, 4, sources.size());
            args.set(ValueLayout.ADDRESS, 8, arena.allocateFrom(descriptor));
            args.set(ValueLayout.ADDRESS, 16, input);
            args.set(ValueLayout.ADDRESS, 24, includes);
            args.set(ValueLayout.JAVA_INT, 32, includeDirs.size() + 1);
            args.set(ValueLayout.ADDRESS, 40, arena.allocateFrom(NativePlatform.current().libraryLookupPath(temp)));
            long offset = 0;
            for (var entry : sources.entrySet()) {
                var data = arena.allocateFrom(ValueLayout.JAVA_BYTE, entry.getValue());
                input.set(ValueLayout.ADDRESS, offset, arena.allocateFrom(entry.getKey()));
                input.set(ValueLayout.ADDRESS, offset + 8, data);
                input.set(ValueLayout.JAVA_LONG, offset + 16, data.byteSize());
                offset += 24;
            }
            for (int i = 0; i < includeDirs.size(); ++i)
                includes.setAtIndex(ValueLayout.ADDRESS, i, arena.allocateFrom(NativePlatform.current().libraryLookupPath(includeDirs.get(i))));
            includes.setAtIndex(ValueLayout.ADDRESS, includeDirs.size(), arena.allocateFrom(NativePlatform.current().libraryLookupPath(scratch)));
            try {
                NativeBindings.checkStatus("rn_compile_shader_pack", (int)bindings.compileShaderPack.invokeExact(args));
            } catch (RuntimeException | Error failure) {
                throw failure;
            } catch (Throwable failure) {
                throw new IllegalStateException("Cannot invoke the native shader compiler", failure);
            }
            NativeShaderPack pack;
            try (var bytes = Files.newInputStream(temp)) {
                pack = readSrp(bytes);
            }
            try {
                Files.move(temp, destination, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            } catch (FileSystemException conflict) {
                // Windows may refuse to replace a concurrently published file while it is open.
                if (!Files.isRegularFile(destination) || Files.mismatch(temp, destination) != -1)
                    throw conflict;
            }
            return pack;
        } finally {
            Files.deleteIfExists(temp);
            Files.deleteIfExists(header);
            Files.deleteIfExists(core);
            Files.deleteIfExists(scratch);
        }
    }

    public static NativeShaderPack readSrp(InputStream input) throws IOException {
        var pack = read(input);
        var header = ByteBuffer.wrap(pack.bytes).order(ByteOrder.LITTLE_ENDIAN);
        if (header.remaining() < 80 || header.getInt(0) != 0x50534e52 || header.getInt(4) != 2 ||
            header.getInt(8) != header.remaining() || header.getLong(16) != TOOLCHAIN_IDENTITY || header.getLong(24) != 0)
            throw new IOException("Invalid RNSP v2 header");
        var crc = new CRC32();
        crc.update(pack.bytes, 0, 12);
        for (int i = 0; i < 4; ++i)
            crc.update(0);
        crc.update(pack.bytes, 16, pack.bytes.length - 16);
        if ((int)crc.getValue() != header.getInt(12))
            throw new IOException("Invalid RNSP v2 checksum");
        return pack;
    }

    /** Read the shader IDs needed for CPU routing. Native registration validates the complete container. */
    public Set<String> shaderIds() {
        var header = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
        if (bytes.length < 80 || header.getInt(4) != 2)
            throw new IllegalArgumentException("Expected RNSP v2");
        var names = section(header, 32);
        var shaders = section(header, 40);
        var ids = new HashSet<String>();
        int nameBudget = MAX_SIZE;
        while (shaders.hasRemaining()) {
            if (shaders.remaining() < 16)
                throw new IllegalArgumentException("Truncated shader record");
            int start = shaders.getInt();
            if (start < 0 || start >= names.limit() || (start != 0 && names.get(start - 1) != 0))
                throw new IllegalArgumentException("Invalid shader ID offset");
            int end = start;
            while (end < names.limit() && names.get(end) != 0) {
                if (--nameBudget < 0)
                    throw new IllegalArgumentException("Excessive shader ID bytes");
                ++end;
            }
            if (start == end || end == names.limit())
                throw new IllegalArgumentException("Invalid shader ID");
            String id = new String(bytes, names.arrayOffset() + start, end - start, StandardCharsets.UTF_8);
            if (!ids.add(id))
                throw new IllegalArgumentException("Duplicate shader " + id);
            shaders.position(shaders.position() + 8);
            int tags = shaders.getInt();
            if (tags < 0 || tags > shaders.remaining() / 8)
                throw new IllegalArgumentException("Invalid shader tags");
            shaders.position(shaders.position() + tags * 8);
        }
        return Set.copyOf(ids);
    }

    static ByteBuffer section(ByteBuffer header, int directoryOffset) {
        int start = header.getInt(directoryOffset), size = header.getInt(directoryOffset + 4);
        if (start < 80 || size <= 0 || start > header.limit() - size)
            throw new IllegalArgumentException("Invalid shader pack section");
        return header.slice(start, size).order(ByteOrder.LITTLE_ENDIAN);
    }

    public int size() {
        return bytes.length;
    }
    MemorySegment copyTo(Arena arena) {
        var copy = arena.allocate(bytes.length, 8);
        MemorySegment.copy(bytes, 0, copy, ValueLayout.JAVA_BYTE, 0, bytes.length);
        return copy;
    }
}
