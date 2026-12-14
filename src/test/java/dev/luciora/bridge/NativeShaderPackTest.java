package dev.luciora.bridge;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.zip.CRC32;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;
@Tag("native")
class NativeShaderPackTest {
    @TempDir
    Path gameDirectory;
    private static byte[] bytes() throws IOException {
        try (var input = NativeShaderPackTest.class.getResourceAsStream("/" + NativeShaderPack.DEFAULT_SRP)) {
            assertNotNull(input);
            return input.readAllBytes();
        }
    }
    @Test
    void borrowedViewsShareImmutableBytesButHaveIndependentLifetimes() {
        var source = new byte[]{1, 2, 3, 4};
        var pack = NativeShaderPack.fromBytes(source);
        Arrays.fill(source, (byte)0);
        try (var outer = Arena.ofConfined()) {
            var first = pack.borrow(outer);
            MemorySegment second;
            try (var inner = Arena.ofConfined()) {
                second = pack.borrow(inner);
                assertEquals(first.address(), second.address());
                assertTrue(second.isReadOnly());
            }
            assertFalse(second.scope().isAlive());
            assertEquals(0x04030201, first.get(JAVA_INT, 0));
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void reloadSharesOnlyByteIdenticalRendererDefaults(NativeEnvironment.Backend backend) throws Exception {
        try (var environment = new NativeEnvironment(NativeTestSupport.locate(gameDirectory), backend,
                NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()))) {
            var original = bytes();
            var bundled = NativeShaderPack.fromBytes(original);
            assertSame(bundled, NativeShaderPack.readSrp(new ByteArrayInputStream(original), bundled));
            original[original.length - 1] ^= 1;
            assertThrows(IOException.class, () -> NativeShaderPack.readSrp(new ByteArrayInputStream(original), bundled));
            original[original.length - 1] ^= 1;
            assertSame(bundled, NativeShaderPack.readSrp(new ByteArrayInputStream(original), bundled));
        }
    }

    private static void checksum(byte[] data) {
        var buffer = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN);
        buffer.putInt(12, 0);
        var crc = new CRC32();
        crc.update(data);
        buffer.putInt(12, (int)crc.getValue());
    }
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void rejectsMalformedPacksAndAllowsRetry(NativeEnvironment.Backend backend) throws Exception {
        try (var environment = new NativeEnvironment(NativeTestSupport.locate(gameDirectory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = environment.createRuntime()) {
            byte[] original = bytes();
            for (String mutation : new String[] {"version", "truncated", "range", "overlap", "checksum", "toolchain", "family", "code", "stage"}) {
                byte[] changed = original.clone();
                var b = ByteBuffer.wrap(changed).order(ByteOrder.LITTLE_ENDIAN);
                switch (mutation) {
                    case "version" -> b.putInt(4, 1);
                    case "truncated" -> changed = Arrays.copyOf(changed, changed.length - 1);
                    case "range" -> b.putInt(32, Integer.MAX_VALUE);
                    case "overlap" -> b.putInt(40, b.getInt(32));
                    case "checksum" -> changed[changed.length - 1] ^= 1;
                    case "toolchain" -> b.putLong(16, 0);
                    case "family" -> b.putInt(b.getInt(48) + 8, -1);
                    case "code" -> b.putInt(b.getInt(64), 3);
                    case "stage" -> b.putInt(b.getInt(72) + 16, -1);
                    default -> throw new AssertionError(mutation);
                }
                if (!mutation.equals("checksum"))
                    checksum(changed);
                var pack = NativeShaderPack.fromBytes(changed);
                var failure = assertThrows(IllegalStateException.class, () -> runtime.createRenderer(pack, NativeTestSupport.submissionMode()), mutation);
                assertFalse(failure.getMessage().isBlank());
            }
            byte[] source = bytes();
            var immutable = NativeShaderPack.fromBytes(source);
            Arrays.fill(source, (byte)0);
            for (int i = 0; i < 2; i++)
                try (var renderer = runtime.createRenderer(immutable, NativeTestSupport.submissionMode())) {
                    // Creation's confined FFM arena is already closed; subsequent GPU resource creation must still work.
                    assertTrue(runtime.deviceInfo().maxTextureSize() > 0);
                }
        }
    }
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void requiresTerrainAndOutputFamiliesAndBindings(NativeEnvironment.Backend backend) throws Exception {
        try (var environment = new NativeEnvironment(NativeTestSupport.locate(gameDirectory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = environment.createRuntime()) {
            for (String required : new String[] {"luciora:terrain", "luciora:output", "SceneColor"}) {
                byte[] data = bytes();
                byte[] needle = (required + "\0").getBytes(StandardCharsets.UTF_8);
                boolean found = false;
                for (int i = 0; i <= data.length - needle.length; i++) {
                    if (Arrays.equals(data, i, i + needle.length, needle, 0, needle.length)) {
                        data[i] = 'X';
                        found = true;
                    }
                }
                assertTrue(found, required);
                checksum(data);
                assertThrows(IllegalStateException.class, () -> runtime.createRenderer(NativeShaderPack.fromBytes(data), NativeTestSupport.submissionMode()), required);
            }
            try (var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode())) {
                assertNotNull(renderer);
            }
        }
    }
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void descriptorFailureClearsOutputAndRejectsAbi10Layout(NativeEnvironment.Backend backend) throws Throwable {
        try (var abi = new NativeTestSupport(gameDirectory); var arena = Arena.ofConfined()) {
            abi.envDesc.set(JAVA_INT, 4, backend == NativeEnvironment.Backend.D3D12 ? 1 : 2);
            assertEquals(0, abi.initEnv(abi.envDesc));
            assertEquals(0, abi.create(abi.desc, abi.output));
            var runtime = abi.output.get(ADDRESS, 0);
            var desc = arena.allocate(24, 8);
            for (int size : new int[] {8, 24}) {
                desc.set(JAVA_INT, 0, size);
                abi.output.set(ADDRESS, 0, MemorySegment.ofAddress(1));
                assertEquals(1, abi.createRenderer(runtime, desc, abi.output));
                assertEquals(MemorySegment.NULL, abi.output.get(ADDRESS, 0));
            }
        }
    }
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void rejectsUnknownOrConflictingSubmissionFlags(NativeEnvironment.Backend backend) throws Throwable {
        try (var abi = new NativeTestSupport(gameDirectory); var arena = Arena.ofConfined()) {
            abi.envDesc.set(JAVA_INT, 4, backend == NativeEnvironment.Backend.D3D12 ? 1 : 2);
            assertEquals(0, abi.initEnv(abi.envDesc));
            assertEquals(0, abi.create(abi.desc, abi.output));
            var runtime = abi.output.get(ADDRESS, 0);
            var desc = arena.allocate(24, 8);
            var shaders = NativeTestSupport.shaders();
            desc.set(JAVA_INT, 0, 24);
            desc.set(ADDRESS, 8, shaders.borrow(arena));
            desc.set(JAVA_LONG, 16, shaders.size());
            for (int flags : new int[] {3, 4, -1}) {
                desc.set(JAVA_INT, 4, flags);
                abi.output.set(ADDRESS, 0, MemorySegment.ofAddress(1));
                assertEquals(1, abi.createRenderer(runtime, desc, abi.output));
                assertEquals(MemorySegment.NULL, abi.output.get(ADDRESS, 0));
            }
        }
    }
}
