package dev.raynium.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.vertex.DefaultVertexFormat;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import dev.raynium.client.renderpearl.ShaderPackReloader;
import dev.raynium.client.pipeline.WorldRenderPassScope;
import dev.raynium.client.pipeline.WorldRenderQueue;
import dev.raynium.client.pipeline.WorldPipelines;
import dev.raynium.client.pipeline.RenderPassEvent;
import dev.raynium.client.pipeline.WorldAttachment;
import dev.raynium.client.pipeline.WorldViewState;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.OptionalDouble;
import java.util.Set;
import java.util.function.Consumer;
import net.minecraft.client.renderer.RenderPipelines;
import net.minecraft.resources.Identifier;
import org.joml.Vector4f;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.EnumSource;

@Tag("native")
class NativeWorldPipelineTest {
    @TempDir Path directory;
    private static final String DESCRIPTOR = """
        {"id":"raynium:gui","passes":[
          {"lightMode":"raynium:immediate","source":"gui.hlsl"},
          {"lightMode":"raynium:urp_forward","source":"world.hlsl"}]}
        """;
    private static final String GUI = """
        #pragma radray_keyword_group TEXTURE "SOLID" "SAMPLED"
        [shader("vertex")] float4 VSMain(float3 p:TEXCOORD0):SV_Position { return float4(p,1); }
        [shader("pixel")] float4 PSMain():SV_Target0 { return float4(1,0,0,1); }
        """;
    private static final String WORLD = """
        [[vk::binding(3,1)]] cbuffer Projection : register(b3,space1) { float4 tint; };
        [shader("vertex")] float4 VSMain(float3 p:TEXCOORD0):SV_Position { return float4(p,1); }
        [shader("pixel")] float4 PSMain():SV_Target0 { return tint; }
        """;

    private static ByteBuffer vertices(int stride) {
        var bytes = ByteBuffer.allocateDirect(stride * 6).order(ByteOrder.nativeOrder());
        int offset = 0;
        for (int[] p : new int[][] {{-1,-1},{3,-1},{-1,3},{-1,3},{3,-1},{-1,-1}}) {
            bytes.putFloat(offset, p[0]).putFloat(offset + 4, p[1]).putFloat(offset + 8, 0.5f).putInt(offset + 12, -1);
            offset += stride;
        }
        return bytes;
    }

    @ParameterizedTest
    @EnumSource(NativeEnvironment.Backend.class)
    void identicalEntityIncludeReusesBakedShaderWithImmediateGeometryAndBuiltinUrp(NativeEnvironment.Backend api) throws Exception {
        var fog = Identifier.withDefaultNamespace("shaders/include/fog.glsl");
        String descriptor = """
            {"id":"raynium:entity","passes":[{"lightMode":"raynium:vanilla_forward","source":"forward.hlsl"},
                                              {"lightMode":"raynium:urp_forward","source":"urp.hlsl"}]}
            """;
        String forward = """
            #pragma radray_keyword_group GEOMETRY "IMMEDIATE" "INSTANCED"
            #pragma radray_keyword_group STYLE "SOLID" "CUTOUT"
            [shader("vertex")] float4 VSMain(float3 p:TEXCOORD0):SV_Position { return float4(p,1); }
            [shader("pixel")] float4 PSMain():SV_Target0 { return float4(1,0,1,1); }
            """;
        String urp = forward.replace("float4(1,0,1,1)", "float4(0,1,0,1)");
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createSrpRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new RayniumGpuDevice(runtime, renderer, true, directory); var vanilla = new NativeRenderPearlTest.Sources();
             var identical = new NativeRenderPearlTest.Sources(Map.of(fog, vanilla.load(fog, "include/fog.glsl")));
             var target = device.createTexture("entity include", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 1, 1, 1, 1);
             var depth = device.createTexture("entity depth", GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.D32_FLOAT, 1, 1, 1, 1);
             var view = device.createTextureView(target); var depthView = device.createTextureView(depth);
             var vb = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, vertices(DefaultVertexFormat.ENTITY.getVertexSize()));
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 1024)) {
            var pack = env.compileShaderPack(descriptor, Map.of("forward.hlsl", forward.getBytes(StandardCharsets.UTF_8),
                "urp.hlsl", urp.getBytes(StandardCharsets.UTF_8)), List.of(), directory.resolve("entity.rnsp"));
            device.replaceShaderPacks(List.of(pack));
            var entity = RenderPipelines.ENTITY_SOLID;
            try (var original = device.compilePipeline(entity, vanilla, Runnable::run).join().finishCompile()) {
                assertNotNull(original);
                assertTrue(device.supportsInstanced(entity, "entity"));
            }
            renderer.registerWorldRenderer("fixture:urp", List.of(new WorldDrawPass(0, "raynium:urp_forward", FilteringSettings.ALL, true, List.of())));
            try (var compiled = device.compilePipeline(entity, identical, Runnable::run).join().finishCompile()) {
                assertNotNull(compiled);
                assertFalse(device.supportsInstanced(entity, "entity"));
                var encoder = device.createCommandEncoder();
                var attachment = RenderPassDescriptor.builder(() -> "entity include").withColorAttachment(view, Optional.of(new Vector4f()))
                    .withDepthAttachment(depthView, OptionalDouble.of(0)).build();
                for (int stage = 0; stage < 2; ++stage) {
                    if (stage == 1) device.setActiveWorldRenderer("fixture:urp");
                    var stream = device.collectWorldDraws(new RenderPass.RenderArea(0, 0, 1, 1), pass -> {
                        pass.setPipeline(compiled);
                        pass.setVertexBuffer(0, vb.slice());
                        pass.draw(6, 1, 0, 0);
                    });
                    device.currentBatch().executeWorldPipeline(stream, attachment);
                    encoder.copyTextureToBuffer(target, read, stage * 512, () -> {}, 0);
                }
                try (var fence = encoder.createFence()) { encoder.submit(); assertTrue(fence.awaitCompletion(-1)); }
                try (var mapped = read.slice().map(true, false)) {
                    var pixels = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                    assertEquals(0xffff00ff, pixels.getInt(0));
                    assertEquals(0xff00ff00, pixels.getInt(512));
                }
            }
        }
    }

    @ParameterizedTest
    @EnumSource(NativeEnvironment.Backend.class)
    void worldDrawAndComputeReadTheSameViewAcrossFrames(NativeEnvironment.Backend api) throws Exception {
        String descriptor = """
            {"id":"raynium:gui","passes":[{"lightMode":"raynium:immediate","source":"gui.hlsl"},
             {"lightMode":"raynium:urp_forward","source":"world.hlsl"},{"lightMode":"fixture:view","source":"image.hlsl"}]}
            """;
        String draw = """
            #include <raynium:common/per_view.hlsli>
            [shader("vertex")] float4 VSMain(float3 p:TEXCOORD0):SV_Position { return float4(p,1); }
            [shader("pixel")] float4 PSMain():SV_Target0 {
                return float4(Proj[0][0], ViewRotation[1][0], InvViewRotation[0][1], 1);
            }
            """;
        String image = """
            #include <raynium:common/per_view.hlsli>
            [[vk::binding(0,1)]] RWTexture2D<float4> Result : register(u0,space1);
            [shader("compute")] [numthreads(1,1,1)] void CSMain() {
                Result[uint2(1,0)] = float4(CameraFraction.x, ClearFogColor.y, WorldFlags & RN_WORLD_SKY, 1);
            }
            """;
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createSrpRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new RayniumGpuDevice(runtime, renderer, true, directory); var sources = new NativeRenderPearlTest.Sources();
             var target = device.createTexture("view samples", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA32_FLOAT, 2, 1, 1, 1);
             var targetView = device.createTextureView(target); var vertices = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, vertices(16));
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 3 * 512)) {
            String root = "assets/fixture/raynium/shaders/", header = "assets/raynium/raynium/shaders/common/per_view.hlsli";
            List<NativeShaderPack> prepared;
            try (var input = java.util.Objects.requireNonNull(getClass().getResourceAsStream("/" + header))) {
                prepared = NativeShaderResourcesTest.loosePacks(env, directory, Map.of(root + "view.shader.json", descriptor,
                    root + "gui.hlsl", GUI, root + "world.hlsl", draw, root + "image.hlsl", image, header, new String(input.readAllBytes(), StandardCharsets.UTF_8)));
            }
            assertEquals(1, prepared.size());
            var pack = prepared.getFirst();
            device.replaceShaderPacks(List.of(pack));
            ShaderPackReloader.prepare(sources, Set.of(), List.of(pack));
            try (var pipeline = device.compilePipeline(RenderPipelines.GUI, sources, Runnable::run).join().finishCompile()) {
                assertNotNull(pipeline);
                renderer.registerWorldRenderer("fixture:per_view", List.of(new WorldDrawPass(0, "raynium:urp_forward", FilteringSettings.ALL, true, List.of()),
                    new WorldImagePass(1, "raynium:gui", "fixture:view", "Default", 0, WorldImagePass.MAIN_COLOR, Map.of(), List.of(),
                        new WorldImagePass.Dispatch("Result", 1, 1, 1))));
                device.setActiveWorldRenderer("fixture:per_view");
                var encoder = device.createCommandEncoder();
                var desc = RenderPassDescriptor.builder(() -> "world").withColorAttachment(targetView, Optional.of(new Vector4f(0))).build();
                var level = new net.minecraft.client.renderer.state.level.LevelRenderState();
                var options = new net.minecraft.client.renderer.state.OptionsRenderState();
                var camera = level.cameraRenderState;
                camera.blockPos = new net.minecraft.core.BlockPos(20_000_000, 0, 0);
                camera.viewRotationMatrix.rotationZ((float)Math.PI / 2);
                for (int i = 0; i < 3; ++i) {
                    float f = 0.25f * (i + 1);
                    camera.pos = new net.minecraft.world.phys.Vec3(20_000_000.0 + f, 0, 0);
                    var view = new WorldViewState(new org.joml.Matrix4f().scaling(f), camera, level, options, new Vector4f(0, 1 - f, 0, 1),
                        i != 1, false, false, false, false);
                    device.recordWorldFrame(desc, Map.of(), view, () -> {
                        try (var pass = device.openWorldStage(() -> desc)) {
                            pass.setPipeline(pipeline);
                            pass.setVertexBuffer(0, vertices.slice());
                            pass.draw(6, 1, 0, 0);
                        }
                    });
                    encoder.copyTextureToBuffer(target, read, i * 512, () -> {}, 0);
                    if (i == 1) encoder.submit();
                }
                try (var fence = encoder.createFence()) { encoder.submit(); assertTrue(fence.awaitCompletion(-1)); }
                try (var mapped = read.slice().map(true, false)) {
                    var pixels = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                    for (int i = 0; i < 3; ++i) {
                        float f = 0.25f * (i + 1);
                        float[] expected = {f, 1, 1, 1, f, 1 - f, i != 1 ? 1 : 0, 1};
                        for (int j = 0; j < expected.length; ++j) assertEquals(expected[j], pixels.getFloat(512 * i + 4 * j), 0.00001f,
                            "view " + i + ", component " + j);
                    }
                }
            }
        }
    }

    @ParameterizedTest
    @EnumSource(NativeEnvironment.Backend.class)
    void runsComputeAndBlitInEventOrderWithNamedFrameTextures(NativeEnvironment.Backend api) throws Exception {
        var logs = new ArrayList<String>();
        String descriptor = """
            {"id":"fixture:frame","passes":[{"lightMode":"fixture:convert","source":"convert.hlsl"},
             {"lightMode":"fixture:copy","source":"copy.hlsl"},{"lightMode":"fixture:patch","source":"patch.hlsl"}]}
            """;
        String compute = """
            [[vk::binding(0,1)]] Texture2D<float4> Scene : register(t0,space1);
            [[vk::binding(1,1)]] RWTexture2D<float4> Result : register(u1,space1);
            [[vk::binding(2,1)]] cbuffer Tint : register(b2,space1) { float4 Extra; };
            [shader("compute")] [numthreads(1,1,1)] void CSMain(uint3 id: SV_DispatchThreadID) {
                Result[id.xy] = Scene.Load(int3(id.xy,0)).bgra + Extra;
            }
            """;
        String blit = """
            [[vk::binding(0,1)]] Texture2D<float4> Source : register(t0,space1);
            [shader("vertex")] float4 VSMain(uint id:SV_VertexID):SV_Position {
                return float4(id == 1 ? 3 : -1, id == 2 ? 3 : -1, 0, 1);
            }
            [shader("pixel")] float4 PSMain(float4 pos:SV_Position):SV_Target0 { return Source.Load(int3(int2(pos.xy),0)); }
            """;
        String patch = """
            [[vk::binding(0,0)]] RWTexture2D<float4> Result : register(u0,space0);
            [shader("compute")] [numthreads(1,1,1)] void CSMain(uint3 id:SV_DispatchThreadID) { Result[id.xy]=float4(1,1,0,1); }
            """;
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(logs));
             var runtime = env.createRuntime(); var renderer = runtime.createSrpRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new RayniumGpuDevice(runtime, renderer, true, directory);
             var redSource = new NativeRenderPearlTest.Sources(Map.of(Identifier.parse("fixture:shaders/phase_red.fsh"),
                 "#version 330\nlayout(location=0) out vec4 color; void main() { color=vec4(1,0,0,1); }"));
             var red = device.compilePipeline(RenderPipeline.builder(RenderPipelines.POST_PROCESSING_SNIPPET)
                 .withLocation(Identifier.parse("fixture:phase_red")).withVertexShader("core/screenquad").withFragmentShader(Identifier.parse("fixture:phase_red"))
                 .withCull(false).withColorTargetState(new ColorTargetState(Optional.empty(), GpuFormat.RGBA32_FLOAT, 15)).build(),
                 redSource, Runnable::run).join().finishCompile();
             var target = device.createTexture("image stages", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_COPY_DST,
                                               GpuFormat.RGBA32_FLOAT, 4, 1, 1, 1);
             var view = device.createTextureView(target);
             var bounds = renderer.createFrameAttachment("world bounds", GpuFormat.RGBA32_FLOAT, 4, 1);
             var snapshot = device.createTexture("before transparency", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC,
                                                 GpuFormat.RGBA32_FLOAT, 4, 1, 1, 1);
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 4096)) {
            var pack = env.compileShaderPack(descriptor, Map.of("convert.hlsl", compute.getBytes(StandardCharsets.UTF_8),
                "copy.hlsl", blit.getBytes(StandardCharsets.UTF_8), "patch.hlsl", patch.getBytes(StandardCharsets.UTF_8)), List.of(), directory.resolve("frame.rnsp"));
            renderer.replaceShaderPacks(List.of(pack));
            String main = WorldImagePass.MAIN_COLOR, temp = "fixture:intermediate";
            var tint = new WorldImagePass.Constants("Tint", ByteBuffer.allocate(16).order(ByteOrder.LITTLE_ENDIAN).putFloat(4, 0.25f).array());
            String rendererId = "fixture:images_" + api.name().toLowerCase(java.util.Locale.ROOT);
            WorldPipelines.register(rendererId, deviceOwner -> List.of(
                new WorldDrawPass(0, null, FilteringSettings.ALL, true, List.of()),
                new WorldImagePass(20, "fixture:frame", "fixture:copy", "Default", 0, main, Map.of("Source", temp), List.of(), null),
                new WorldImagePass(10, "fixture:frame", "fixture:convert", "Default", 0, temp, Map.of("Scene", main), List.of(tint),
                                   new WorldImagePass.Dispatch("Result", 4, 1, 1))));
            WorldPipelines.registerFeature(rendererId, "fixture:patch", owner -> List.of(
                new WorldImagePass(30, "fixture:frame", "fixture:patch", "Default", 0, main, Map.of(), List.of(), new WorldImagePass.Dispatch("Result", 1, 1, 1))));
            WorldPipelines.install(renderer, rendererId);
            var stream = device.collectWorldDraws(new RenderPass.RenderArea(0, 0, 4, 1), pass -> {});
            var encoder = device.createCommandEncoder();
            for (int run = 0; run < 2; ++run) {
                var clear = new Vector4f(run == 0 ? 1 : 0, 0, run == 1 ? 1 : 0, 1);
                device.currentBatch().executeWorldPipeline(stream, RenderPassDescriptor.builder(() -> "image stages").withColorAttachment(view, Optional.of(clear)).build());
                encoder.copyTextureToBuffer(target, read, run * 512, () -> {}, 0);
            }
            var worldMain = RenderPassDescriptor.builder(() -> "world main").withColorAttachment(view, Optional.of(new Vector4f(1, 0, 0, 1))).build();
            var stage = RenderPassDescriptor.builder(() -> "world stage").withColorAttachment(view).build();
            device.recordWorldFrame(worldMain, () -> {
                for (int i = 0; i < 2; ++i) {
                    try (var pass = WorldRenderPassScope.open(() -> encoder.createRenderPass(stage))) {}
                }
            });
            encoder.copyTextureToBuffer(target, read, 1024, () -> {}, 0);
            renderer.registerWorldRenderer("fixture:semantic_copy", List.of(new WorldImagePass(0, "fixture:frame", "fixture:copy", "Default", 0,
                main, Map.of("Source", WorldAttachment.DEPTH_BOUNDS.textureName), List.of(), null)));
            device.setActiveWorldRenderer("fixture:semantic_copy");
            device.recordWorldFrame(worldMain, Map.of(WorldAttachment.DEPTH_BOUNDS, bounds),
                () -> encoder.clearColorTexture(bounds, new Vector4f(0.125f, 0.25f, 0.5f, 1)));
            encoder.copyTextureToBuffer(target, read, 1536, () -> {}, 0);
            renderer.registerWorldRenderer(WorldPipelines.VANILLA, List.of(
                new WorldImagePass(RenderPassEvent.BEFORE_TRANSPARENCY.value(), "fixture:frame", "fixture:copy", "Default", 0,
                    WorldAttachment.DEPTH_BOUNDS.textureName, Map.of("Source", main), List.of(), null),
                new WorldImagePass(10, "fixture:frame", "fixture:patch", "Default", 0, main, Map.of(), List.of(), new WorldImagePass.Dispatch("Result", 1, 1, 1))));
            device.setActiveWorldRenderer(WorldPipelines.VANILLA);
            var green = RenderPassDescriptor.builder(() -> "recorded vanilla attachment").withColorAttachment(view, Optional.of(new Vector4f(0, 1, 0, 1))).build();
            var timeline = new RenderPassEvent.Timeline();
            Map<WorldAttachment, GpuTexture> attachments = Map.of(WorldAttachment.DEPTH_BOUNDS, snapshot);
            device.recordWorldFrame(worldMain, attachments, null, timeline, false, () -> {
                try (var pass = device.openWorldStage(green)) {
                    device.advanceWorldEvent(RenderPassEvent.BEFORE_OPAQUE);
                    device.advanceWorldEvent(RenderPassEvent.BEFORE_TRANSPARENCY);
                    pass.setPipeline(red);
                    pass.draw(3, 1, 0, 0);
                }
            });
            encoder.copyTextureToBuffer(snapshot, read, 2560, () -> {}, 0);
            encoder.copyTextureToBuffer(target, read, 3584, () -> {}, 0);
            device.recordWorldFrame(worldMain, attachments, null, timeline, true, () -> {
                encoder.clearColorTexture(target, new Vector4f(0, 0, 1, 1));
                device.advanceWorldEvent(RenderPassEvent.BEFORE_OVERLAYS);
            });
            encoder.copyTextureToBuffer(target, read, 2048, () -> {}, 0);
            encoder.copyTextureToBuffer(snapshot, read, 3072, () -> {}, 0);
            try (var fence = encoder.createFence()) { encoder.submit(); assertTrue(fence.awaitCompletion(-1)); }
            try (var mapped = read.slice().map(true, false)) {
                var pixels = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                for (int run = 0; run < 3; ++run) for (int x = 0; x < 4; ++x) {
                    int blueClear = run % 2;
                    float[] expected = x == 0 ? new float[]{1, 1, 0, 1} : new float[]{blueClear, 0.25f, 1 - blueClear, 1};
                    for (int i = 0; i < 4; ++i) assertEquals(expected[i], pixels.getFloat(run * 512 + x * 16 + i * 4));
                }
                float[] semantic = {0.125f, 0.25f, 0.5f, 1};
                for (int i = 0; i < 16; ++i) assertEquals(semantic[i % 4], pixels.getFloat(1536 + 4 * i));
                for (int x = 0; x < 4; ++x) {
                    float[] vanilla = x == 0 ? new float[]{1, 1, 0, 1} : new float[]{0, 0, 1, 1};
                    float[] opaque = {0, 1, 0, 1};
                    for (int i = 0; i < 4; ++i) {
                        assertEquals(vanilla[i], pixels.getFloat(2048 + x * 16 + 4 * i));
                        assertEquals(opaque[i], pixels.getFloat(2560 + x * 16 + 4 * i));
                        assertEquals(opaque[i], pixels.getFloat(3072 + x * 16 + 4 * i));
                        assertEquals(i == 0 || i == 3 ? 1f : 0f, pixels.getFloat(3584 + x * 16 + 4 * i));
                    }
                }
            }
            assertTrue(logs.stream().noneMatch(line -> line.contains("VALIDATION") || line.contains("ERROR")), logs.toString());
        }
    }

    @ParameterizedTest
    @EnumSource(NativeEnvironment.Backend.class)
    void builtinWorldPassSurvivesGlslOverridesAndSkipsCustomPipelines(NativeEnvironment.Backend api) throws Exception {
        var logs = new ArrayList<String>();
        var overrides = Map.of(
            Identifier.parse("minecraft:shaders/core/gui.vsh"), "#version 450\nlayout(location=0) in vec3 Position; void main(){gl_Position=vec4(Position,1.0);}",
            Identifier.parse("minecraft:shaders/core/gui.fsh"), "#version 450\nlayout(location=0) out vec4 fragColor; void main(){fragColor=vec4(0,0,1,1);}");
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(logs));
             var runtime = env.createRuntime(); var renderer = runtime.createSrpRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new RayniumGpuDevice(runtime, renderer, true, directory);
             var overridden = new NativeRenderPearlTest.Sources(overrides); var identical = new NativeRenderPearlTest.Sources();
             var target = device.createTexture("world isolation", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_COPY_DST, GpuFormat.RGBA8_UNORM, 4, 1, 1, 1);
             var view = device.createTextureView(target); var vb = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, vertices(16));
             var tint = device.createBuffer(null, GpuBuffer.USAGE_UNIFORM, ByteBuffer.allocateDirect(256).order(ByteOrder.nativeOrder()).putFloat(4, 1).putFloat(12, 1));
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 6 * 512)) {
            var pack = env.compileShaderPack(DESCRIPTOR, Map.of("gui.hlsl", GUI.getBytes(StandardCharsets.UTF_8), "world.hlsl", WORLD.getBytes(StandardCharsets.UTF_8)),
                                             List.of(), directory.resolve("gui.rnsp"));
            for (var source : List.of(overridden, identical)) ShaderPackReloader.prepare(source, Set.of(), List.of(pack));
            var original = RenderPipelines.GUI;
            var registered = RenderPipelines.register(RenderPipeline.builder(RenderPipelines.GUI_SNIPPET).withLocation(original.getLocation()).build());
            var lazy = RenderPipeline.builder(RenderPipelines.GUI_SNIPPET).withLocation(Identifier.parse("fixture:lazy_gui")).build();
            try (var changed = device.compilePipeline(original, overridden, Runnable::run).join().finishCompile();
                 var mod = device.compilePipeline(registered, identical, Runnable::run).join().finishCompile();
                 var dynamic = device.compilePipeline(lazy, identical, Runnable::run).join().finishCompile();
                 var reused = device.compilePipeline(original, identical, Runnable::run).join().finishCompile()) {
                assertNotNull(changed); assertNotNull(mod); assertNotNull(dynamic); assertNotNull(reused);
                var all = List.of(changed, mod, dynamic, reused);
                Consumer<RenderPass> draws = pass -> {
                    pass.setVertexBuffer(0, vb.slice());
                    pass.setUniform("Projection", tint);
                    pass.setUniform("DynamicTransforms", tint);
                    for (int x = 0; x < all.size(); ++x) {
                        (x == 0 ? WorldRenderQueue.CLOUDS : WorldRenderQueue.WEATHER).mark(pass);
                        pass.setPipeline(all.get(x));
                        pass.enableScissor(x, 0, 1, 1);
                        pass.draw(6, 1, 0, 0);
                    }
                };
                var encoder = device.createCommandEncoder();
                var area = new RenderPass.RenderArea(0, 0, 4, 1);
                var passTarget = RenderPassDescriptor.builder(() -> "isolation").withColorAttachment(view, Optional.of(new Vector4f(0))).build();
                renderer.registerWorldRenderer("fixture:urp", List.of(new WorldDrawPass(0, "raynium:urp_forward", FilteringSettings.ALL, true, List.of())));
                device.currentBatch().executeWorldPipeline(device.collectWorldDraws(area, draws), passTarget);
                encoder.copyTextureToBuffer(target, read, 0, () -> {}, 0);
                device.setActiveWorldRenderer("fixture:urp");
                device.currentBatch().executeWorldPipeline(device.collectWorldDraws(area, draws), passTarget);
                encoder.copyTextureToBuffer(target, read, 512, () -> {}, 0);
                try (var pass = encoder.createRenderPass(passTarget)) { draws.accept(pass); }
                encoder.copyTextureToBuffer(target, read, 1024, () -> {}, 0);
                try (var pass = WorldRenderPassScope.open(() -> encoder.createRenderPass(passTarget))) { draws.accept(pass); }
                encoder.copyTextureToBuffer(target, read, 1536, () -> {}, 0);
                int cloudQueue = WorldRenderQueue.CLOUDS.queue();
                renderer.registerWorldRenderer("fixture:clouds", List.of(new WorldDrawPass(0, "raynium:urp_forward",
                    new FilteringSettings(cloudQueue, cloudQueue, -1, List.of(), List.of()), true, List.of())));
                device.setActiveWorldRenderer("fixture:clouds");
                device.recordWorldFrame(passTarget, () -> {
                    encoder.clearColorTexture(target, new Vector4f(1, 0, 1, 1));
                    var auxiliary = RenderPassDescriptor.builder(() -> "vanilla auxiliary before geometry").withColorAttachment(view).build();
                    try (var pass = encoder.createRenderPass(auxiliary)) { draws.accept(pass); }
                    try (var pass = device.openWorldStage(() -> passTarget)) { draws.accept(pass); }
                });
                encoder.copyTextureToBuffer(target, read, 2048, () -> {}, 0);
                try (var pass = encoder.createRenderPass(passTarget)) { draws.accept(pass); }
                encoder.copyTextureToBuffer(target, read, 2560, () -> {}, 0);
                try (var fence = encoder.createFence()) { encoder.submit(); assertTrue(fence.awaitCompletion(-1)); }
                int red = 0xff0000ff, green = 0xff00ff00, blue = 0xffff0000;
                int[] ordinary = {blue, red, red, red}, world = {green, 0, 0, green};
                int purple = 0xffff00ff;
                int[][] expected = {ordinary, world, ordinary, world, {green, purple, purple, purple}, ordinary};
                try (var mapped = read.slice().map(true, false)) {
                    var pixels = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                    for (int i = 0; i < expected.length; ++i) for (int x = 0; x < expected[i].length; ++x)
                        assertEquals(expected[i][x], pixels.getInt(i * 512 + x * 4), "pass " + i + " pixel " + x);
                }
            } finally { RenderPipelines.register(original); }
            assertTrue(logs.stream().noneMatch(line -> line.contains("VALIDATION") || line.contains("ERROR")), logs.toString());
        }
    }
}
