package dev.raynium.bridge;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.renderpearl.api.device.GpuSurface.PresentMode;
import com.mojang.renderpearl.api.pipeline.PolygonMode;
import com.mojang.renderpearl.api.pipeline.RenderPipeline;
import dev.raynium.client.renderpearl.CommandTape;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import dev.raynium.client.renderpearl.ShaderPackResources;
import dev.raynium.harness.catalog.VanillaPipelineCatalog;
import java.io.IOException;
import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandles;
import java.lang.reflect.Proxy;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.FileSystems;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;
import net.fabricmc.loader.api.ModContainer;
import net.minecraft.network.chat.Component;
import net.minecraft.server.packs.FilePackResources;
import net.minecraft.server.packs.PackLocationInfo;
import net.minecraft.server.packs.PackType;
import net.minecraft.server.packs.repository.Pack;
import net.minecraft.server.packs.repository.PackCompatibility;
import net.minecraft.server.packs.repository.PackSource;
import net.minecraft.server.packs.resources.MultiPackResourceManager;
import net.minecraft.world.flag.FeatureFlagSet;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;

@Tag("native")
class NativeShaderResourcesTest {
    private final TextureReadbacks readbacks = new TextureReadbacks();
    @TempDir
    Path game;
    private final List<String> logs = new ArrayList<>();
    private static final String DESCRIPTOR = """
        {"id":"fixture:material","passes":[{"source":"src/main.hlsl","lightMode":"fixture:color"}]}
        """;
    private static final String ROOT = """
        #include "first.hlsli"
        [shader("vertex")] float4 VSMain(uint vertex:SV_VertexID):SV_Position {
            return float4(vertex == 1 ? 3 : -1, vertex == 2 ? 3 : -1, 0, 1);
        }
        [shader("pixel")] float4 PSMain():SV_Target0 { return color(); }
        """;

    private List<NativeShaderPack> prepare(NativeEnvironment env, String descriptor, String leaf) throws IOException {
        return loosePacks(env, game, Map.of("assets/fixture/raynium/shaders/fixture.shader.json", descriptor, "assets/fixture/raynium/shaders/src/main.hlsl", ROOT, "assets/fixture/raynium/shaders/src/first.hlsli", "#include <shared/color.hlsli>\n", "assets/fixture/raynium/shaders/shared/color.hlsli", leaf));
    }

    static List<NativeShaderPack> loosePacks(NativeEnvironment env, Path game, Map<String, String> sources) throws IOException {
        Path jar = game.resolve("shaders.zip");
        try (var zip = new ZipOutputStream(Files.newOutputStream(jar))) {
            for (var entry : sources.entrySet()) {
                zip.putNextEntry(new ZipEntry(entry.getKey()));
                zip.write(entry.getValue().getBytes(StandardCharsets.UTF_8));
                zip.closeEntry();
            }
        }
        var location = new PackLocationInfo("fixture", Component.literal("fixture"), PackSource.BUILT_IN, Optional.empty());
        var metadata = new Pack.Metadata(Component.literal("fixture"), PackCompatibility.COMPATIBLE, FeatureFlagSet.of(), List.of());
        var supplier = new FilePackResources.FileResourcesSupplier(jar);
        try (var resources = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, supplier.openResources(location, metadata).toList())) {
            return new ShaderPackResources(env, game).prepare(resources);
        }
    }

    private long countPacks() throws IOException {
        try (var files = Files.list(game.resolve(".raynium/shader-cache/v3"))) {
            return files.filter(file -> file.toString().endsWith(".rnsp")).count();
        }
    }

    @ParameterizedTest
    @MethodSource("dev.raynium.bridge.NativeTestSupport#supportedBackends")
    void freshProcessHitsSameDiskPackWithoutLoadingCompiler(NativeEnvironment.Backend api) throws Exception {
        for (String run : List.of("cold", "hit")) {
            String distribution = System.getProperty("raynium.test.shader.distribution");
            var args = new ArrayList<>(List.of(game.toString(), run, api.name()));
            if (distribution != null)
                args.add(distribution);
            NativeTestSupport.runIsolated(getClass(), game, run, args, distribution == null);
        }
        assertEquals(1, countPacks());
    }

    public static void main(String[] args) throws Throwable {
        var fixture = new NativeShaderResourcesTest();
        fixture.game = Path.of(args[0]);
        try (var jar = args.length == 4 ? FileSystems.newFileSystem(Path.of(args[3])) : null) {
            NativeLibraryLocator.Payload payload;
            if (jar == null) {
                payload = NativeTestSupport.locate(fixture.game);
            } else {
                var mod = (ModContainer)Proxy.newProxyInstance(ModContainer.class.getClassLoader(), new Class<?>[] {ModContainer.class},
                                                               (proxy, method, params) -> {
                                                                   if (!method.getName().equals("findPath"))
                                                                       throw new UnsupportedOperationException(method.getName());
                                                                   return Optional.of(jar.getPath("/" + params[0])).filter(Files::isRegularFile);
                                                               });
                payload = new NativeLibraryLocator(fixture.game, mod).locate().orElseThrow();
            }
            String outputResource = "/" + NativeShaderPack.DEFAULT_SRP;
            NativeShaderPack builtins;
            try (var input = jar == null ? NativeShaderResourcesTest.class.getResourceAsStream(outputResource) : Files.newInputStream(jar.getPath(outputResource))) {
                builtins = NativeShaderPack.readSrp(input);
            }
            var api = NativeEnvironment.Backend.valueOf(args[2]);
            try (var env = new NativeEnvironment(payload, api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(fixture.logs));
                 var runtime = env.createRuntime();
                 var renderer = runtime.createRenderer(builtins, NativeTestSupport.submissionMode());
                 var device = new RayniumGpuDevice(runtime, renderer, false, fixture.game)) {
                for (boolean reload : List.of(false, true)) {
                    if (reload)
                        device.replaceShaderPacks(List.of(builtins));
                    checkDefaultPipelines(device);
                    assertFalse(NativeModuleProbe.isNativeModuleLoaded(payload.compilerPath()));
                    for (String name : List.of("shaderc", "spirv-cross")) {
                        assertFalse(NativeModuleProbe.isNativeModuleLoaded(Path.of(System.mapLibraryName(name))), name);
                    }
                }
                var packs = fixture.prepare(env, DESCRIPTOR,
                                            "#include <core/platform.hlsli>\n#include <core/math.hlsli>\nfloat4 color() { return float4(pow2(1.0),0,0,1); }");
                assertEquals(!args[1].equals("hit"), NativeModuleProbe.hasCompilerWorker(payload.workerPath()));
                assertFalse(NativeModuleProbe.isNativeModuleLoaded(payload.compilerPath()));
                device.replaceShaderPacks(packs);
                try (var target = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK)) {
                    var tape = device.currentBatch();
                    tape.blitMaterial(target, "fixture:material", "fixture:color", 0, "Default", List.of(), List.of());
                    fixture.readbacks.copy(renderer, tape, new CommandTape.Region(target, 0, 0, 0, 0, 1, 1), 1);
                    var encoder = device.createCommandEncoder();
                    try (var fence = encoder.createFence()) {
                        encoder.submit();
                        assertTrue(fence.awaitCompletion(-1));
                    }
                    assertArrayEquals(new byte[] {-1, 0, 0, -1}, fixture.readbacks.take(renderer, 1).orElseThrow().rgba());
                }
            }
            assertFalse(NativeModuleProbe.isNativeModuleLoaded(payload.libraryPath()));
            if (NativePlatform.current() == NativePlatform.WINDOWS_X64 || args[1].equals("hit"))
                assertFalse(NativeModuleProbe.isNativeModuleLoaded(payload.compilerPath()));
            try (var env = new NativeEnvironment(payload, api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(fixture.logs));
                 var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
                 var device = new RayniumGpuDevice(runtime, renderer, false, fixture.game);
                 var shader = device.compilePipeline(NativeRenderPearlTest.pushPipeline().withPushConstantSize(16).build(),
                                                     NativeRenderPearlTest.PUSH_SHADER, Runnable::run)
                                  .join()
                                  .finishCompile()) {
                assertNotNull(shader);
                assertEquals(!args[1].equals("hit"), NativeModuleProbe.hasCompilerWorker(payload.workerPath()));
                assertFalse(NativeModuleProbe.isNativeModuleLoaded(payload.compilerPath()));
            }
            assertFalse(NativeModuleProbe.isNativeModuleLoaded(payload.libraryPath()));
            if (NativePlatform.current() == NativePlatform.WINDOWS_X64 || args[1].equals("hit"))
                assertFalse(NativeModuleProbe.isNativeModuleLoaded(payload.compilerPath()));
        }
    }

    private static void checkDefaultPipelines(RayniumGpuDevice device) throws Exception {
        var pipelines = new ArrayList<RenderPipeline>();
        for (var entry : VanillaPipelineCatalog.create().entries())
            pipelines.add(entry.pipeline());
        for (var stage : NativePostEffectsTest.vanillaStages())
            pipelines.add(NativePostEffectsTest.pipeline(stage));
        try (var source = new NativeRenderPearlTest.Sources()) {
            for (var pipeline : pipelines) {
                if (pipeline.getPolygonMode() == PolygonMode.WIREFRAME && !device.getDeviceInfo().features().wireframeFillMode())
                    continue;
                try (var compiled = device.compilePipeline(pipeline, source, Runnable::run).join().finishCompile()) {
                    assertNotNull(compiled, pipeline.getLocation().toString());
                }
            }
        }
    }

    @Test
    void jarDependenciesAndDescriptorInvalidateDiskCacheAcrossEnvironments() throws Throwable {
        var payload = NativeTestSupport.locate(game);
        String red = "float4 color() { return float4(1,0,0,1); }";
        String blue = red.replace("1,0,0,1", "0,0,1,1");
        try (var env = new NativeEnvironment(payload, NativeTestSupport.supportedBackends().getFirst(), false, NativeTestSupport.recordingLogger(logs))) {
            assertEquals(1, prepare(env, DESCRIPTOR, red).size());
        }
        try (var env = new NativeEnvironment(payload, NativeTestSupport.supportedBackends().getFirst(), false, NativeTestSupport.recordingLogger(logs))) {
            boolean residentBeforeCacheHit = NativeModuleProbe.isNativeModuleLoaded(payload.compilerPath());
            assertEquals(1, prepare(env, DESCRIPTOR, red).size());
            assertEquals(residentBeforeCacheHit, NativeModuleProbe.isNativeModuleLoaded(payload.compilerPath()));
            assertEquals(1, countPacks());
            prepare(env, DESCRIPTOR, blue);
            assertFalse(NativeModuleProbe.isNativeModuleLoaded(payload.compilerPath()));
            prepare(env, DESCRIPTOR.replace("fixture:color", "fixture:second"), blue);
            assertEquals(3, countPacks());
            assertThrows(IllegalStateException.class, () -> prepare(env, DESCRIPTOR, "invalid HLSL"));
            assertEquals(3, countPacks());
        }
    }

    static final String BLIT_DESCRIPTOR = """
        {"id":"fixture:paint","stripRules":[{"CHANNEL":"unused"}],"passes":[{"source":"paint.hlsl","lightMode":"fixture:forward"}]}
        """;
    static final String BLIT_HLSL = """
        #include <core/platform.hlsli>
        #pragma radray_keyword_group CHANNEL "normal" "swap" "unused"
        #define normal 0
        #define swap 1
        #define unused 2
        VK_BINDING(0,0) cbuffer PerView : register(b0,space0) { float4 Tint; };
        VK_BINDING(0,2) Texture2D<float4> Image : register(t0,space2);
        [shader("vertex")] float4 VSMain(uint id : SV_VertexID) : SV_Position {
            return float4(id == 1 ? 3 : -1, id == 2 ? 3 : -1, 0, 1);
        }
        [shader("pixel")] float4 PSMain(float4 pos : SV_Position) : SV_Target0 {
            float4 color = Tint * Image.Load(int3(int2(pos.xy), 0));
        #if CHANNEL == swap
            color = color.bgra;
        #endif
            return color;
        }
        """;

    void draw(NativeRenderer renderer, CommandTape tape, NativeTexture source, NativeTexture target, String mode, String channel,
              int red, int green, long capture) {
        var tint = ByteBuffer.allocate(16).order(ByteOrder.LITTLE_ENDIAN).putFloat(red).putFloat(green).putFloat(0).putFloat(1);
        tape.blitMaterial(target, "fixture:paint", mode, 0, "CHANNEL=" + channel,
                          List.of(new CommandTape.BlitTexture("Image", source)), List.of(new CommandTape.BlitConstants("PerView", tint.array())));
        readbacks.copy(renderer, tape, new CommandTape.Region(target, 0, 0, 0, 0, 1, 1), capture);
    }

    @ParameterizedTest
    @MethodSource("dev.raynium.bridge.NativeTestSupport#supportedBackends")
    void readsVariantsAndViewsAcrossMaterialReload(NativeEnvironment.Backend backend) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(game), backend, true, NativeTestSupport.recordingLogger(logs));
             var runtime = env.createRuntime();
             var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var device = new RayniumGpuDevice(runtime, renderer, true, game);
             var source = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT);
             var first = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var second = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK)) {
            var old = env.compileShaderPack(BLIT_DESCRIPTOR, Map.of("paint.hlsl", BLIT_HLSL.getBytes(StandardCharsets.UTF_8)), List.of(), game.resolve("old.rnsp"));
            assertSharedVertexStages(game.resolve("old.rnsp"));
            String inverted = BLIT_HLSL.replace("return color;", "return float4(1-color.rgb,color.a);");
            var next = env.compileShaderPack(BLIT_DESCRIPTOR, Map.of("paint.hlsl", inverted.getBytes(StandardCharsets.UTF_8)), List.of(), game.resolve("new.rnsp"));
            device.replaceShaderPacks(List.of(old));
            var invalidOutput = env.compileShaderPack(BLIT_DESCRIPTOR.replace("fixture:paint", "raynium:output").replace("fixture:forward", "raynium:immediate"),
                                                      Map.of("paint.hlsl", inverted.getBytes(StandardCharsets.UTF_8)), List.of(), game.resolve("invalid-output.rnsp"));
            assertThrows(IllegalStateException.class, () -> renderer.replaceShaderPacks(List.of(invalidOutput)));
            var tape = device.currentBatch();
            tape.clearColor(new CommandTape.Region(source, 0, 0, 0, 0, 1, 1), 1, 1, 1, 1);
            draw(renderer, tape, source, first, "fixture:forward", "normal", 1, 0, 71);
            draw(renderer, tape, source, first, "fixture:forward", "normal", 0, 1, 72);
            draw(renderer, tape, source, first, "fixture:forward", "swap", 1, 0, 73);
            // Reload while this tape is still open. No GPU wait between generations.
            device.replaceShaderPacks(List.of(next));
            for (int frame = 0; frame < 4; ++frame) {
                draw(renderer, device.currentBatch(), source, second, "fixture:forward", "normal", 1, 0, 74 + frame);
                device.createCommandEncoder().submit();
            }
            var last = device.currentBatch();
            last.clearColor(new CommandTape.Region(second, 0, 0, 0, 0, 1, 1), 1, 0, 1, 1);
            draw(renderer, last, source, second, "fixture:urp", "normal", 1, 0, 78);
            draw(renderer, last, source, second, "fixture:forward", "unused", 1, 0, 79);
            source.close();
            second.close();
            device.createCommandEncoder().submit();
            renderer.flush();
            int[] expected = {0xff0000ff, 0x00ff00ff, 0x0000ffff, 0x00ffffff, 0x00ffffff, 0x00ffffff, 0x00ffffff, 0xff00ffff, 0xff00ffff};
            for (int i = 0; i < expected.length; ++i)
                assertEquals(expected[i], ByteBuffer.wrap(readbacks.take(renderer, 71 + i).orElseThrow().rgba()).getInt(), "capture " + (71 + i));
        }
    }

    @ParameterizedTest
    @MethodSource("dev.raynium.bridge.NativeTestSupport#supportedBackends")
    void registeredRasterPipelineOwnsItsMaterialAfterSourceIsReleased(NativeEnvironment.Backend backend) throws Exception {
        String descriptor = """
            {"id":"fixture:flat","passes":[{"lightMode":"fixture:forward","source":"flat.hlsl","pushConstants":["Tint"]}]}
            """;
        String hlsl = """
            #include <core/platform.hlsli>
            struct ColorBlock { float4 color; };
            VK_PUSH_CONSTANT
            ConstantBuffer<ColorBlock> Tint : register(b0, space2);
            [shader("vertex")] float4 VSMain(uint id : SV_VertexID) : SV_Position {
                return float4(float2((id << 1) & 2, id & 2) * 2 - 1, 0.5, 1);
            }
            [shader("pixel")] float4 PSMain() : SV_Target0 { return Tint.color; }
            """;
        try (var env = new NativeEnvironment(NativeTestSupport.locate(game), backend, true, NativeTestSupport.recordingLogger(logs));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var target = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var tape = new CommandTape(renderer); var arena = Arena.ofConfined()) {
            var pack = env.compileShaderPack(descriptor, Map.of("flat.hlsl", hlsl.getBytes(StandardCharsets.UTF_8)), List.of(), game.resolve("flat.rnsp"));
            renderer.replaceShaderPacks(List.of(pack));
            int[] state = {0, 0, 8, 0, 0, 0, 0, 0, 1, NativeTexture.Format.RGBA8.ordinal(), 15, 0, 0, 0, 0, 0, 0, 0};
            long raster;
            try (var material = renderer.registerMaterial("fixture:flat")) {
                raster = renderer.registerMaterialPipeline(material, "fixture:forward", "Default", 0, state);
            }
            try {
                renderer.replaceShaderPacks(List.of());
                // A direct ABI caller records a one-pixel pass, a vertexless triangle, and the pass end.
                var commands = arena.allocate(72 + 80 + 8, 8);
                var wire = commands.asByteBuffer().order(ByteOrder.nativeOrder());
                wire.putInt(12).putInt(72).putInt(1).putInt(0).putInt(0).putInt(0).putInt(1).putInt(1);
                wire.putLong(target.handle()).putInt(0).putInt(0).putInt(1).putInt(0);
                wire.position(72);
                wire.putInt(14).putInt(80).putLong(raster).putInt(0).putInt(3).putInt(1).putInt(0).putInt(0).putInt(0);
                wire.putInt(0).putInt(0).putInt(1).putInt(1).putInt(0).putInt(16);
                wire.putFloat(64.0f / 255).putFloat(1).putFloat(128.0f / 255).putFloat(1);
                wire.putInt(13).putInt(8);
                renderer.submitFrame(commands, MemorySegment.NULL, null);
                readbacks.copy(renderer, tape, new CommandTape.Region(target, 0, 0, 0, 0, 1, 1), 861);
                tape.submit();
                renderer.flush();
                assertArrayEquals(new byte[] {64, -1, (byte)128, -1}, readbacks.take(renderer, 861).orElseThrow().rgba());
            } finally {
                renderer.destroyPipeline(raster);
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.raynium.bridge.NativeTestSupport#supportedBackends")
    void registeredMaterialKeepsItsGenerationAfterCloseAndUnmount(NativeEnvironment.Backend backend) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(game), backend, true, NativeTestSupport.recordingLogger(logs));
             var runtime = env.createRuntime();
             var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var source = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT);
             var target = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var tape = new CommandTape(renderer)) {
            var pack = env.compileShaderPack(BLIT_DESCRIPTOR, Map.of("paint.hlsl", BLIT_HLSL.getBytes(StandardCharsets.UTF_8)), List.of(), game.resolve("old.rnsp"));
            renderer.replaceShaderPacks(List.of(pack));
            assertThrows(IllegalStateException.class, () -> renderer.registerMaterial("fixture:absent"));
            var tex = List.of(new CommandTape.BlitTexture("Image", source));
            var tint = ByteBuffer.allocate(16).order(ByteOrder.LITTLE_ENDIAN).putFloat(1).putFloat(0).putFloat(0).putFloat(1);
            var cb = List.of(new CommandTape.BlitConstants("PerView", tint.array()));
            var pixel = new CommandTape.Region(target, 0, 0, 0, 0, 1, 1);
            try (var old = renderer.registerMaterial("fixture:paint"); var alias = renderer.registerMaterial("fixture:paint")) {
                String nextSource = BLIT_HLSL.replace("return color;", "return color.bgra;");
                var next = env.compileShaderPack(BLIT_DESCRIPTOR, Map.of("paint.hlsl", nextSource.getBytes(StandardCharsets.UTF_8)), List.of(), game.resolve("new.rnsp"));
                renderer.replaceShaderPacks(List.of(next));
                try (var current = renderer.registerMaterial("fixture:paint")) {
                    renderer.replaceShaderPacks(List.of());
                    assertThrows(IllegalStateException.class, () -> renderer.registerMaterial("fixture:paint"));
                    tape.clearColor(new CommandTape.Region(source, 0, 0, 0, 0, 1, 1), 1, 1, 1, 1);
                    tape.blitMaterial(target, old, "fixture:forward", 0, "CHANNEL=normal", tex, cb);
                    readbacks.copy(renderer, tape, pixel, 91);
                    old.close();
                    assertThrows(IllegalStateException.class, () -> tape.blitMaterial(target, old, "fixture:forward", 0, "CHANNEL=normal", tex, cb));
                    tape.blitMaterial(target, current, "fixture:forward", 0, "CHANNEL=normal", tex, cb);
                    readbacks.copy(renderer, tape, pixel, 92);
                    tape.blitMaterial(target, alias, "fixture:forward", 0, "CHANNEL=normal", tex, cb);
                    readbacks.copy(renderer, tape, pixel, 93);
                }
            }
            assertTrue(tape.submit().success());
            renderer.flush();
            assertEquals(0xff0000ff, ByteBuffer.wrap(readbacks.take(renderer, 91).orElseThrow().rgba()).getInt());
            assertEquals(0x0000ffff, ByteBuffer.wrap(readbacks.take(renderer, 92).orElseThrow().rgba()).getInt());
            assertEquals(0xff0000ff, ByteBuffer.wrap(readbacks.take(renderer, 93).orElseThrow().rgba()).getInt());
            try (var retire = new CommandTape(renderer)) {
                assertTrue(retire.submit().success());
                renderer.flush();
            }
        }
    }

    @FunctionalInterface
    interface QueueGate {
        void set(NativeRuntime runtime, boolean hold) throws Throwable;
    }

    @ParameterizedTest
    @MethodSource("dev.raynium.bridge.NativeTestSupport#supportedBackends")
    void reloadsMaterialsWhilePreviousDrawIsHeldOnGpu(NativeEnvironment.Backend backend) throws Throwable {
        try (var arena = Arena.ofConfined()) {
            checkInFlightReload(game, backend, queueGate(arena));
        }
    }

    static QueueGate queueGate(Arena arena) throws ReflectiveOperationException {
        var library = SymbolLookup.libraryLookup(Path.of(System.getProperty("raynium.test.queue-gate")), arena);
        var gate = Linker.nativeLinker().downcallHandle(library.find("setQueueGate").orElseThrow(),
                                                        FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.ADDRESS, ValueLayout.ADDRESS, ValueLayout.JAVA_INT));
        var fence = arena.allocate(ValueLayout.ADDRESS);
        var handle = MethodHandles.privateLookupIn(NativeRuntime.class, MethodHandles.lookup())
                         .findVarHandle(NativeRuntime.class, "handle", MemorySegment.class);
        return (runtime, hold) -> {
            var pointer = (MemorySegment)handle.get(runtime);
            assertEquals(0, (int)gate.invokeExact(pointer, fence, hold ? 1 : 0));
        };
    }

    void checkInFlightReload(Path directory, NativeEnvironment.Backend backend, QueueGate gate) throws Throwable {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, true,
                                             NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new RayniumGpuDevice(runtime, renderer, true, directory);
             var source = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT);
             var oldTarget = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var newTarget = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK)) {
            String shader = BLIT_HLSL;
            String descriptor = BLIT_DESCRIPTOR;
            var old = env.compileShaderPack(descriptor, Map.of("paint.hlsl", shader.getBytes(StandardCharsets.UTF_8)), List.of(), directory.resolve("old.rnsp"));
            var next = env.compileShaderPack(descriptor, Map.of("paint.hlsl", shader.replace("return color;", "return color.bgra;").getBytes(StandardCharsets.UTF_8)),
                                             List.of(), directory.resolve("next.rnsp"));
            device.replaceShaderPacks(List.of(old));
            device.currentBatch().clearColor(new CommandTape.Region(source, 0, 0, 0, 0, 1, 1), 1, 1, 1, 1);
            device.createCommandEncoder().submit();
            renderer.flush();
            var tape = device.currentBatch();
            draw(renderer, tape, source, oldTarget, "fixture:forward", "normal", 1, 0, 85);
            try (var oldFence = tape.createFence()) {
                gate.set(runtime, true);
                try {
                    device.replaceShaderPacks(List.of(next));
                    var replaced = new AtomicInteger();
                    var second = device.currentBatch();
                    draw(renderer, second, source, newTarget, "fixture:forward", "normal", 1, 0, 86);
                    second.onSubmitted(replaced::incrementAndGet);
                    device.createCommandEncoder().submit();
                    long deadline = System.nanoTime() + 5_000_000_000L;
                    while (replaced.get() == 0 && System.nanoTime() < deadline)
                        renderer.pollCompleted();
                    assertEquals(1, replaced.get());
                    assertFalse(oldFence.awaitCompletion(0));
                } finally {
                    gate.set(runtime, false);
                }
                renderer.flush();
                assertEquals(0xff0000ff, ByteBuffer.wrap(readbacks.take(renderer, 85).orElseThrow().rgba()).getInt());
                assertEquals(0x0000ffff, ByteBuffer.wrap(readbacks.take(renderer, 86).orElseThrow().rgba()).getInt());
            }
        }
    }

    private static void assertSharedVertexStages(Path path) throws IOException {
        var data = ByteBuffer.wrap(Files.readAllBytes(path)).order(ByteOrder.LITTLE_ENDIAN);
        int codes = data.getInt(64), end = codes + data.getInt(68);
        var targets = new ArrayList<Integer>();
        while (codes < end) {
            targets.add(data.getInt(codes));
            codes += 24 + data.getInt(codes + 4);
        }
        assertEquals(6, targets.size());
        int start = data.getInt(72);
        assertEquals(2 * 2 * 2 * 20, data.getInt(76));
        int[][][] indices = new int[2][2][2];
        for (int pos = start; pos < start + data.getInt(76); pos += 20) {
            int variant = data.getInt(pos + 4), stage = data.getInt(pos + 8), pool = data.getInt(pos + 16);
            indices[targets.get(pool)][variant][stage] = pool;
        }
        for (var variants : indices) {
            assertEquals(variants[0][0], variants[1][0]);
            assertNotEquals(variants[0][1], variants[1][1]);
        }
    }

    @ParameterizedTest
    @MethodSource("dev.raynium.bridge.NativeTestSupport#supportedBackends")
    void replacesMountedOutputAcrossSubmittedFrames(NativeEnvironment.Backend backend) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(game), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(logs));
             var window = new NativeWindowSurfaceTest.Window();
             var runtime = env.createRuntime();
             var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var chain = window.attach(renderer, 640, 360, PresentMode.IMMEDIATE);
             var stream = getClass().getResourceAsStream("/" + NativeShaderPack.DEFAULT_SRP)) {
            var output = NativeShaderPack.readSrp(stream);
            for (int i = 0; i < 6; ++i) {
                renderer.replaceShaderPacks(i % 3 == 2 ? List.of() : List.of(output));
                if (i == 1)
                    assertThrows(IllegalStateException.class, () -> renderer.replaceShaderPacks(List.of(output, output)));
                window.pump();
                assertTrue(NativeTestSupport.blit(renderer, chain));
            }
        }
    }
}
