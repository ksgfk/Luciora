package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.concurrent.Executors;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

@Tag("native")
class NativeShaderCompilerTest {
    @TempDir
    Path game;
    private static final String DESCRIPTOR = """
        {"id":"test:shader","tags":{"luciora:domain":"test:fixture"},"stripRules":[{"QUALITY":"low"}],
         "passes":[{"source":"test.hlsl","lightMode":"test:first"},{"source":"test.hlsl","lightMode":"test:second","state":{"depthWrite":true}}]}
        """;
    private static final String HLSL = """
        #pragma radray_keyword_group QUALITY "low" "high"
        [shader("vertex")] float4 VSMain(float3 p:POSITION):SV_Position { return float4(p,1); }
        [shader("pixel")] float4 PSMain():SV_Target0 { return float4(1,0,0,1); }
        """;

    @Test
    void compilesDualTargetFamiliesWithoutDeviceAndDrainsBeforeUnload() throws Throwable {
        var payload = NativeTestSupport.locate(game);
        boolean linux = NativePlatform.current() == NativePlatform.LINUX_X64;
        long handler = linux ? segmentationFaultHandler() : 0;
        Path output = game.resolve("test.lcsp");
        try (var env = new NativeEnvironment(payload, NativeTestSupport.supportedBackends().getFirst(), false, NativeTestSupport.recordingLogger(new ArrayList<>()));
             var workers = Executors.newFixedThreadPool(2)) {
            NativeModuleProbe.assertCompilerState(payload, false);
            var sources = Map.of("test.hlsl", HLSL.getBytes(StandardCharsets.UTF_8));
            var first = workers.submit(() -> env.compileShaderPack(DESCRIPTOR, sources, List.of(), output));
            var second = workers.submit(() -> env.compileShaderPack(DESCRIPTOR, sources, List.of(), output));
            assertEquals(first.get().size(), second.get().size());
            NativeModuleProbe.assertCompilerState(payload, true);
            if (linux)
                assertFalse(Files.readString(Path.of("/proc/self/maps")).contains("libdxcompiler.so"));
            byte[] bytes = Files.readAllBytes(output);
            var buffer = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
            assertEquals(3, buffer.getInt(4));
            int codeOffset = buffer.getInt(64);
            int codeEnd = codeOffset + buffer.getInt(68);
            int codeCount = 0;
            while (codeOffset < codeEnd) {
                codeOffset += 24 + buffer.getInt(codeOffset + 4);
                ++codeCount;
            }
            assertEquals(codeEnd, codeOffset);
            assertEquals(4, codeCount);
            assertEquals(env.shaderToolchain(), buffer.getLong(16));
            var pack = first.get();
            assertEquals(List.of("test:shader"), List.copyOf(pack.shaderIds()));
            var builtin = NativeShaderPack.builtinSrp();
            for (var backend : NativeTestSupport.supportedBackends()) {
                assertEquals(0, pack.reflection("test:shader", "test:first", 0, "QUALITY=high", backend).pixelLocalWordCount());
                var paired = builtin.reflection("luciora:world_kernels", "luciora:oit_composite", 0, "Default", backend);
                try (var arena = Arena.ofConfined()) {
                    var spirv = paired.pixelLocalWords(builtin.copyTo(arena));
                    assertEquals(0x07230203, spirv.get(ValueLayout.JAVA_INT, 0));
                    assertEquals((long)paired.pixelLocalWordCount() * Integer.BYTES, spirv.byteSize());
                }
                var info = pack.shaderInterface("test:shader", "test:first", 0, "QUALITY=high", backend);
                assertEquals(3, info.stages());
                assertEquals(new SrpShaderInterface.Vertex("POSITION", 0, 0, 3), info.vertices().getFirst());
                assertThrows(SrpShaderInterface.MissingVariant.class, () -> pack.shaderInterface("test:shader", "test:first", 0, "QUALITY=low", backend));
            }
            var passes = buffer.slice(buffer.getInt(48), buffer.getInt(52)).order(ByteOrder.LITTLE_ENDIAN);
            assertEquals(2 * 32, passes.remaining());
            assertNotEquals(passes.getInt(0), passes.getInt(32)); // Independent LightMode names.
            assertNotEquals(passes.getInt(4), passes.getInt(36)); // Independent render state.
            assertEquals(passes.getInt(8), passes.getInt(40));    // Shared compiled family.
            assertEquals(4 * 20, buffer.getInt(76));              // One retained variant, two stages, two targets.
            assertThrows(IllegalStateException.class, () -> env.compileShaderPack(DESCRIPTOR, Map.of("test.hlsl", new byte[] {0}), List.of(), output));
            var mixed = """
                {"id":"test:mixed","passes":[{"source":"simple.hlsl","lightMode":"test:draw",
                "spirv":{"vertex":"vertex.spv","pixel":"fragment.spv"}}]}
                """;
            byte[] simple = HLSL.substring(HLSL.indexOf("[shader")).getBytes(StandardCharsets.UTF_8);
            for (byte[] invalid : List.of(new byte[] {3}, new byte[20],
                                          ByteBuffer.allocate(24)
                                              .order(ByteOrder.LITTLE_ENDIAN)
                                              .putInt(0x07230203)
                                              .putInt(0x10500)
                                              .putInt(0)
                                              .putInt(2)
                                              .putInt(0)
                                              .putInt(3 << 16)
                                              .array())) {
                var malformed = Map.of("simple.hlsl", simple, "vertex.spv", invalid, "fragment.spv", invalid);
                assertThrows(IllegalStateException.class, () -> env.compileShaderPack(mixed, malformed, List.of(), output));
            }
            assertArrayEquals(bytes, Files.readAllBytes(output));
        }
        if (linux)
            assertEquals(handler, segmentationFaultHandler(), "DXC changed the JVM signal handler");
        NativeModuleProbe.assertCompilerState(payload, false);
        assertFalse(NativeModuleProbe.isNativeModuleLoaded(payload.libraryPath()));
    }
    private static long segmentationFaultHandler() throws Throwable {
        var linker = Linker.nativeLinker();
        var sigaction = linker.downcallHandle(linker.defaultLookup().find("sigaction").orElseThrow(),
                                              FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.ADDRESS, ValueLayout.ADDRESS));
        try (var arena = Arena.ofConfined()) {
            // Linux x86_64 glibc sigaction starts with the handler, followed by mask, flags and restorer.
            var action = arena.allocate(152, 8);
            if ((int)sigaction.invokeExact(11, MemorySegment.NULL, action) != 0)
                throw new IllegalStateException("Cannot query SIGSEGV disposition");
            return action.get(ValueLayout.ADDRESS, 0).address();
        }
    }
}
