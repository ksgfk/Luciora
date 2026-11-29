package dev.raynium.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.vertex.DefaultVertexFormat;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.raynium.client.pipeline.WorldFrameGraph;
import dev.raynium.client.pipeline.WorldRenderQueue;
import dev.raynium.client.pipeline.WorldViewState;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import dev.raynium.client.renderpearl.ShaderPackReloader;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Objects;
import java.util.Optional;
import java.util.OptionalDouble;
import java.util.Set;
import java.util.function.Consumer;
import net.minecraft.client.renderer.RenderPipelines;
import net.minecraft.client.renderer.state.OptionsRenderState;
import net.minecraft.client.renderer.state.level.LevelRenderState;
import net.minecraft.core.BlockPos;
import net.minecraft.resources.Identifier;
import net.minecraft.world.phys.Vec3;
import org.joml.Matrix4f;
import org.joml.Vector4f;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.EnumSource;

@Tag("native")
class NativeWorldPipelineTest {
    @TempDir
    Path directory;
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
        #include <core/platform.hlsli>
        VK_BINDING(3,1) cbuffer Projection : register(b3,space1) { float4 tint; };
        [shader("vertex")] float4 VSMain(float3 p:TEXCOORD0):SV_Position { return float4(p,1); }
        [shader("pixel")] float4 PSMain():SV_Target0 { return tint; }
        """;

    private static ByteBuffer vertices(int stride) {
        var bytes = ByteBuffer.allocateDirect(stride * 6).order(ByteOrder.nativeOrder());
        int offset = 0;
        for (int[] p : new int[][] {{-1, -1}, {3, -1}, {-1, 3}, {-1, 3}, {3, -1}, {-1, -1}}) {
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
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new RayniumGpuDevice(runtime, renderer, true, directory); var vanilla = new NativeRenderPearlTest.Sources();
             var identical = new NativeRenderPearlTest.Sources(Map.of(fog, vanilla.load(fog, "include/fog.glsl")));
             var target = device.createTexture("entity include", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 1, 1, 1, 1);
             var depth = device.createTexture("entity depth", GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.D32_FLOAT, 1, 1, 1, 1);
             var view = device.createTextureView(target); var depthView = device.createTextureView(depth);
             var vb = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, vertices(DefaultVertexFormat.ENTITY.getVertexSize()));
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 1024)) {
            var pack = env.compileShaderPack(descriptor, Map.of("forward.hlsl", forward.getBytes(StandardCharsets.UTF_8), "urp.hlsl", urp.getBytes(StandardCharsets.UTF_8)), List.of(), directory.resolve("entity.rnsp"));
            device.replaceShaderPacks(List.of(pack));
            var entity = RenderPipelines.ENTITY_SOLID;
            try (var original = device.compilePipeline(entity, vanilla, Runnable::run).join().finishCompile()) {
                assertNotNull(original);
                assertTrue(device.supportsInstanced(entity, "entity"));
            }
            try (var compiled = device.compilePipeline(entity, identical, Runnable::run).join().finishCompile()) {
                assertNotNull(compiled);
                assertFalse(device.supportsInstanced(entity, "entity"));
                var encoder = device.createCommandEncoder();
                var attachment = RenderPassDescriptor.builder(() -> "entity include").withColorAttachment(view, Optional.of(new Vector4f())).withDepthAttachment(depthView, OptionalDouble.of(0)).build();
                for (int stage = 0; stage < 2; ++stage) {
                    if (stage == 1)
                        device.setActiveWorldRenderer("raynium:test_urp");
                    device.recordWorldNode(attachment, Map.of(), null, WorldFrameGraph.CLEAR | WorldFrameGraph.MAIN, () -> {
                        assertThrows(IllegalStateException.class, encoder::submit);
                        try (var pass = device.openWorldStage(attachment)) {
                            WorldRenderQueue.SOLID_FEATURES.mark(pass);
                            pass.setPipeline(compiled);
                            pass.setVertexBuffer(0, vb.slice());
                            pass.draw(6, 1, 0, 0);
                        }
                    });
                    encoder.copyTextureToBuffer(target, read, stage * 512, () -> {}, 0);
                }
                try (var fence = encoder.createFence()) {
                    encoder.submit();
                    assertTrue(fence.awaitCompletion(-1));
                }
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
    void worldDrawReadsTheViewOfItsOwnNodeAcrossBatches(NativeEnvironment.Backend api) throws Exception {
        String descriptor = """
            {"id":"raynium:gui","passes":[{"lightMode":"raynium:immediate","source":"gui.hlsl"},
             {"lightMode":"raynium:urp_forward","source":"world.hlsl"}]}
            """;
        String draw = """
            #include <raynium:common/per_view.hlsli>
            #include <raynium:common/rn_target.hlsli>
            [shader("vertex")] float4 VSMain(float3 p:TEXCOORD0):SV_Position { return rnTargetClip(float4(p,1)); }
            [shader("pixel")] float4 PSMain(float4 position:SV_Position):SV_Target0 {
                if (position.x >= 1) return float4(CameraFraction.x, ClearFogColor.y, WorldFlags & RN_WORLD_SKY, 1);
                return float4(Proj[0][0], ViewRotation[1][0], InvViewRotation[0][1], 1);
            }
            """;
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new RayniumGpuDevice(runtime, renderer, true, directory); var sources = new NativeRenderPearlTest.Sources();
             var target = device.createTexture("view samples", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA32_FLOAT, 2, 1, 1, 1);
             var depth = device.createTexture("view depth", GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.D32_FLOAT, 2, 1, 1, 1);
             var depthView = device.createTextureView(depth);
             var targetView = device.createTextureView(target); var vertices = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, vertices(16));
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 3 * 512)) {
            String root = "assets/fixture/raynium/shaders/", common = "assets/raynium/raynium/shaders/common/";
            var files = new HashMap<>(Map.of(root + "view.shader.json", descriptor, root + "gui.hlsl", GUI, root + "world.hlsl", draw));
            for (String header : List.of("per_view.hlsli", "rn_target.hlsli")) {
                try (var input = Objects.requireNonNull(getClass().getResourceAsStream("/" + common + header))) {
                    files.put(common + header, new String(input.readAllBytes(), StandardCharsets.UTF_8));
                }
            }
            var prepared = NativeShaderResourcesTest.loosePacks(env, directory, files);
            assertEquals(1, prepared.size());
            var pack = prepared.getFirst();
            device.replaceShaderPacks(List.of(pack));
            ShaderPackReloader.prepare(sources, Set.of(), List.of(pack));
            try (var pipeline = device.compilePipeline(RenderPipelines.GUI, sources, Runnable::run).join().finishCompile()) {
                assertNotNull(pipeline);
                device.setActiveWorldRenderer("raynium:test_urp");
                var encoder = device.createCommandEncoder();
                var desc = RenderPassDescriptor.builder(() -> "world").withColorAttachment(targetView).withDepthAttachment(depthView).build();
                var level = new LevelRenderState();
                var options = new OptionsRenderState();
                var camera = level.cameraRenderState;
                camera.blockPos = new BlockPos(20_000_000, 0, 0);
                camera.viewRotationMatrix.rotationZ((float)Math.PI / 2);
                for (int i = 0; i < 3; ++i) {
                    float f = 0.25f * (i + 1);
                    camera.pos = new Vec3(20_000_000.0 + f, 0, 0);
                    var view = new WorldViewState(new Matrix4f().scaling(f), camera, level, options, new Vector4f(0, 1 - f, 0, 1),
                                                  i != 1, false, false, false, false);
                    device.recordWorldNode(desc, Map.of(), view, WorldFrameGraph.CLEAR | WorldFrameGraph.MAIN, () -> {
                        try (var pass = device.openWorldStage(desc)) {
                            pass.setPipeline(pipeline);
                            pass.setVertexBuffer(0, vertices.slice());
                            pass.draw(6, 1, 0, 0);
                        }
                    });
                    encoder.copyTextureToBuffer(target, read, i * 512, () -> {}, 0);
                    if (i == 1)
                        encoder.submit();
                }
                try (var fence = encoder.createFence()) {
                    encoder.submit();
                    assertTrue(fence.awaitCompletion(-1));
                }
                try (var mapped = read.slice().map(true, false)) {
                    var pixels = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                    for (int i = 0; i < 3; ++i) {
                        float f = 0.25f * (i + 1);
                        float[] expected = {f, 1, 1, 1, f, 1 - f, i != 1 ? 1 : 0, 1};
                        for (int j = 0; j < expected.length; ++j)
                            assertEquals(expected[j], pixels.getFloat(512 * i + 4 * j), 0.00001f,
                                         "view " + i + ", component " + j);
                    }
                }
            }
        }
    }

    @ParameterizedTest
    @EnumSource(NativeEnvironment.Backend.class)
    void builtinWorldPassSurvivesGlslOverridesAndOverlaysCustomGeometry(NativeEnvironment.Backend api) throws Exception {
        var logs = new ArrayList<String>();
        var overrides = Map.of(
            Identifier.parse("minecraft:shaders/core/gui.vsh"), "#version 450\nlayout(location=0) in vec3 Position; void main(){gl_Position=vec4(Position,1.0);}",
            Identifier.parse("minecraft:shaders/core/gui.fsh"), "#version 450\nlayout(location=0) out vec4 fragColor; void main(){fragColor=vec4(0,0,1,1);}");
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(logs));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new RayniumGpuDevice(runtime, renderer, true, directory);
             var overridden = new NativeRenderPearlTest.Sources(overrides); var identical = new NativeRenderPearlTest.Sources();
             var target = device.createTexture("world isolation", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_COPY_DST, GpuFormat.RGBA8_UNORM, 4, 1, 1, 1);
             var depth = device.createTexture("isolation depth", GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.D32_FLOAT, 4, 1, 1, 1);
             var depthView = device.createTextureView(depth);
             var view = device.createTextureView(target); var vb = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, vertices(16));
             var tint = device.createBuffer(null, GpuBuffer.USAGE_UNIFORM, ByteBuffer.allocateDirect(256).order(ByteOrder.nativeOrder()).putFloat(4, 1).putFloat(12, 1));
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 3 * 512)) {
            var pack = env.compileShaderPack(DESCRIPTOR, Map.of("gui.hlsl", GUI.getBytes(StandardCharsets.UTF_8), "world.hlsl", WORLD.getBytes(StandardCharsets.UTF_8)),
                                             List.of(), directory.resolve("gui.rnsp"));
            for (var source : List.of(overridden, identical))
                ShaderPackReloader.prepare(source, Set.of(), List.of(pack));
            var original = RenderPipelines.GUI;
            var registered = RenderPipelines.register(RenderPipeline.builder(RenderPipelines.GUI_SNIPPET).withLocation(original.getLocation()).build());
            var lazy = RenderPipeline.builder(RenderPipelines.GUI_SNIPPET).withLocation(Identifier.parse("fixture:lazy_gui")).build();
            try (var changed = device.compilePipeline(original, overridden, Runnable::run).join().finishCompile();
                 var mod = device.compilePipeline(registered, identical, Runnable::run).join().finishCompile();
                 var dynamic = device.compilePipeline(lazy, identical, Runnable::run).join().finishCompile();
                 var reused = device.compilePipeline(original, identical, Runnable::run).join().finishCompile()) {
                assertNotNull(changed);
                assertNotNull(mod);
                assertNotNull(dynamic);
                assertNotNull(reused);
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
                var passTarget = RenderPassDescriptor.builder(() -> "isolation").withColorAttachment(view).withDepthAttachment(depthView).build();
                for (int lane = 0; lane < 2; ++lane) {
                    if (lane == 1)
                        device.setActiveWorldRenderer("raynium:test_urp");
                    device.recordWorldNode(passTarget, Map.of(), null, WorldFrameGraph.CLEAR | WorldFrameGraph.MAIN, () -> {
                        try (var pass = device.openWorldStage(passTarget)) {
                            draws.accept(pass);
                        }
                    });
                    encoder.copyTextureToBuffer(target, read, lane * 512, () -> {}, 0);
                }
                try (var pass = encoder.createRenderPass(passTarget)) {
                    draws.accept(pass);
                }
                encoder.copyTextureToBuffer(target, read, 1024, () -> {}, 0);
                try (var fence = encoder.createFence()) {
                    encoder.submit();
                    assertTrue(fence.awaitCompletion(-1));
                }
                int red = 0xff0000ff, green = 0xff00ff00, blue = 0xffff0000;
                int[] ordinary = {blue, red, red, red}, world = {green, red, red, green};
                int[][] expected = {ordinary, world, ordinary};
                try (var mapped = read.slice().map(true, false)) {
                    var pixels = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                    for (int i = 0; i < expected.length; ++i)
                        for (int x = 0; x < expected[i].length; ++x)
                            assertEquals(expected[i][x], pixels.getInt(i * 512 + x * 4), "pass " + i + " pixel " + x);
                }
            } finally {
                RenderPipelines.register(original);
            }
            assertTrue(logs.stream().noneMatch(line -> line.contains("VALIDATION") || line.contains("ERROR")), logs.toString());
        }
    }
}
