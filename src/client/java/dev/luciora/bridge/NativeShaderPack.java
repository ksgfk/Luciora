package dev.luciora.bridge;

import java.io.IOException;
import java.io.InputStream;
import java.io.UncheckedIOException;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.ref.Reference;
import java.nio.charset.StandardCharsets;
import java.nio.file.FileSystemException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.Collections;
import java.util.HashSet;
import java.util.TreeMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ConcurrentMap;
/** Immutable, shared CPU asset. Native entry points borrow its storage for the duration of each call. */
public final class NativeShaderPack {
    public static final String DEFAULT_SRP = "assets/luciora/luciora/shaders/default.lcsp";

    static NativeShaderPack builtinSrp() {
        try (var in = Objects.requireNonNull(NativeShaderPack.class.getResourceAsStream("/" + DEFAULT_SRP))) {
            return readSrp(in);
        } catch (IOException error) {
            throw new UncheckedIOException("Reading " + DEFAULT_SRP, error);
        }
    }

    private static final class Headers {
        static final Map<String, String> SOURCES = load();

        private static Map<String, String> load() {
            var headers = new TreeMap<String, String>();
            for (String path : List.of("core/platform", "core/pixel_local", "core/math", "core/frame", "core/color",
                                       "lighting/lights", "bsdf/fresnel", "bsdf/principled", "bsdf/microfacet",
                                       "common/per_view", "common/lc_target")) {
                String name = path + ".hlsli";
                String namespace = path.startsWith("common/") ? "luciora" : "radray";
                try (var input = NativeShaderPack.class.getResourceAsStream("/assets/" + namespace + "/luciora/shaders/" + name)) {
                    if (input == null)
                        throw new IllegalStateException("Missing packaged shader header " + name);
                    headers.put(name, new String(input.readAllBytes(), StandardCharsets.UTF_8));
                } catch (IOException failure) {
                    throw new UncheckedIOException(failure);
                }
            }
            return Collections.unmodifiableMap(headers);
        }
    }

    public static Map<String, String> headers() {
        return Headers.SOURCES;
    }

    public static final int MAX_SIZE = 64 << 20;
    private volatile Set<String> ids;
    private final MemorySegment bytes;
    private final ConcurrentMap<SrpShaderInterface.Key, SrpShaderInterface.Reflection> interfaces = new ConcurrentHashMap<>();

    public SrpShaderInterface shaderInterface(String shader, String mode, long mask, String variant, NativeEnvironment.Backend backend) {
        return reflection(shader, mode, mask, variant, backend).layout();
    }

    SrpShaderInterface.Reflection reflection(String shader, String mode, long mask, String variant, NativeEnvironment.Backend backend) {
        var pass = new SrpShaderInterface.Key(shader, mode, mask, variant, backend);
        return interfaces.computeIfAbsent(pass, key -> NativeEnvironment.reflect(api -> SrpShaderInterface.read(api, this, key)));
    }

    private NativeShaderPack(byte[] bytes) {
        var storage = Arena.ofAuto().allocate(bytes.length, 8);
        MemorySegment.copy(bytes, 0, storage, ValueLayout.JAVA_BYTE, 0, bytes.length);
        this.bytes = storage.asReadOnly();
    }

    public static NativeShaderPack fromBytes(byte[] bytes) {
        if (bytes.length == 0 || bytes.length > MAX_SIZE)
            throw new IllegalArgumentException("Invalid shader pack size");
        return new NativeShaderPack(bytes);
    }

    public static NativeShaderPack read(InputStream input) throws IOException {
        return read(input, null);
    }

    private static NativeShaderPack read(InputStream input, NativeShaderPack bundled) throws IOException {
        byte[] bytes = input.readNBytes(MAX_SIZE + 1);
        if (bytes.length == 0 || bytes.length > MAX_SIZE)
            throw new IOException("Invalid shader pack size");
        if (bundled != null && bytes.length == bundled.size() && bundled.bytes.mismatch(MemorySegment.ofArray(bytes)) == -1)
            return bundled;
        return new NativeShaderPack(bytes);
    }

    static NativeShaderPack compile(NativeBindings bindings, String descriptor, Map<String, byte[]> sources, List<Path> includeDirs, Path target) throws IOException {
        Path destination = target.toAbsolutePath().normalize();
        Files.createDirectories(destination.getParent());
        Path scratch = Files.createTempDirectory(destination.getParent(), ".compile-");
        Path temp = scratch.resolve("program.lcsp");
        try (Arena arena = Arena.ofConfined()) {
            for (var entry : headers().entrySet()) {
                Path path = scratch.resolve(entry.getKey());
                Files.createDirectories(path.getParent());
                Files.writeString(path, entry.getValue(), StandardCharsets.UTF_8);
            }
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
                NativeBindings.checkStatus("lc_compile_shader_pack", (int)bindings.compileShaderPack.invokeExact(args));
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
            for (String name : headers().keySet())
                Files.deleteIfExists(scratch.resolve(name));
            for (String folder : List.of("core", "lighting", "bsdf", "common"))
                Files.deleteIfExists(scratch.resolve(folder));
            Files.deleteIfExists(scratch);
        }
    }

    public static NativeShaderPack readSrp(InputStream input) throws IOException {
        return readSrp(input, null);
    }

    /** Only byte-identical resources may use the renderer's immutable built-in pack. */
    public static NativeShaderPack readSrp(InputStream input, NativeShaderPack bundled) throws IOException {
        var pack = read(input, bundled);
        try {
            pack.shaderIds();
        } catch (IllegalArgumentException failure) {
            throw new IOException("Invalid LCSP pack", failure);
        }
        return pack;
    }

    public Set<String> shaderIds() {
        if (ids == null)
            ids = NativeEnvironment.reflect(this::inspect);
        return ids;
    }

    private Set<String> inspect(NativeBindings api) {
        try (Arena arena = Arena.ofConfined()) {
            var data = borrow(arena);
            var size = arena.allocate(ValueLayout.JAVA_INT);
            var count = arena.allocate(ValueLayout.JAVA_INT);
            if ((int)api.inspectShaderPack.invokeExact(data, data.byteSize(), MemorySegment.NULL, 0, size, count) != 0)
                throw new IllegalArgumentException("Invalid shader pack");
            int length = size.get(ValueLayout.JAVA_INT, 0);
            var names = arena.allocate(length);
            NativeBindings.checkStatus("lc_inspect_shader_pack", (int)api.inspectShaderPack.invokeExact(data, data.byteSize(), names, length, size, count));
            var result = new HashSet<String>();
            for (int i = 0, offset = 0; i < count.get(ValueLayout.JAVA_INT, 0); ++i) {
                String name = names.getString(offset);
                result.add(name);
                offset += name.getBytes(StandardCharsets.UTF_8).length + 1;
            }
            return Set.copyOf(result);
        } catch (RuntimeException | Error e) {
            throw e;
        } catch (Throwable e) {
            throw new IllegalStateException("Cannot inspect shader pack", e);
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
