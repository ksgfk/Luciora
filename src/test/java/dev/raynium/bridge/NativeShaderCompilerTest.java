package dev.raynium.bridge;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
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
        {"id":"test:shader","tags":{"raynium:domain":"test:fixture"},"stripRules":[{"QUALITY":"low"}],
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
        try (var arena = Arena.ofConfined()) {
            var dll = arena.allocateFrom(NativeLibrary.windowsLibraryPath(payload.compilerPath()), StandardCharsets.UTF_16LE);
            MethodHandle getModule = Linker.nativeLinker().downcallHandle(
                SymbolLookup.libraryLookup("kernel32.dll", arena).find("GetModuleHandleW").orElseThrow(),
                FunctionDescriptor.of(ValueLayout.ADDRESS, ValueLayout.ADDRESS));
            Path output = game.resolve("shader-cache/v3/test.rnsp");
            try (var env = new NativeEnvironment(payload, NativeEnvironment.Backend.D3D12, false, NativeTestSupport.recordingLogger(new ArrayList<>()));
                 var workers = Executors.newFixedThreadPool(2)) {
                assertEquals(MemorySegment.NULL, (MemorySegment)getModule.invokeExact(dll));
                var sources = Map.of("test.hlsl", HLSL.getBytes(StandardCharsets.UTF_8));
                var first = workers.submit(() -> env.compileShaderPack(DESCRIPTOR, sources, List.of(), output));
                var second = workers.submit(() -> env.compileShaderPack(DESCRIPTOR, sources, List.of(), output));
                assertEquals(first.get().size(), second.get().size());
                assertNotEquals(MemorySegment.NULL, (MemorySegment)getModule.invokeExact(dll));
                byte[] bytes = Files.readAllBytes(output);
                var buffer = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
                assertEquals(2, buffer.getInt(4));
                int codeOffset = buffer.getInt(64);
                int codeEnd = codeOffset + buffer.getInt(68);
                int codeCount = 0;
                while (codeOffset < codeEnd) {
                    codeOffset += 24 + buffer.getInt(codeOffset + 4);
                    ++codeCount;
                }
                assertEquals(codeEnd, codeOffset);
                assertEquals(4, codeCount);
                var passes = NativeShaderPack.section(buffer, 48);
                assertEquals(2 * 24, passes.remaining());
                assertNotEquals(passes.getInt(0), passes.getInt(24)); // Independent LightMode names.
                assertNotEquals(passes.getInt(4), passes.getInt(28)); // Independent render state.
                assertEquals(passes.getInt(8), passes.getInt(32));    // Shared compiled family.
                assertEquals(4 * 20, buffer.getInt(76));              // One retained variant, two stages, two targets.
                assertThrows(IllegalStateException.class, () -> env.compileShaderPack(DESCRIPTOR, Map.of("test.hlsl", new byte[] {0}), List.of(), output));
                assertArrayEquals(bytes, Files.readAllBytes(output));
            }
            assertEquals(MemorySegment.NULL, (MemorySegment)getModule.invokeExact(dll));
        }
    }
}
