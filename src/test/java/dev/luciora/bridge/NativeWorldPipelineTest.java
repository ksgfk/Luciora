package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.vertex.DefaultVertexFormat;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.client.pipeline.WorldFrameGraph;
import dev.luciora.client.pipeline.WorldRenderQueue;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.renderpearl.ShaderPackReloader;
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
import net.minecraft.client.gui.GuiPipeline;
import net.minecraft.client.renderer.pipeline.RenderPipelines;
import net.minecraft.client.renderer.pipeline.variant.EntityRenderPipelineVariant;
import net.minecraft.resources.Identifier;
import org.joml.Matrix4f;
import org.joml.Vector4f;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;

@Tag("native")
class NativeWorldPipelineTest {
    @TempDir
    Path directory;
    private static final String DESCRIPTOR = """
        {"id":"luciora:gui","passes":[
          {"lightMode":"luciora:immediate","source":"gui.hlsl"}]}
        """;
    private static final String GUI = """
        #pragma radray_keyword_group TEXTURE "SOLID" "SAMPLED"
        [shader("vertex")] float4 VSMain(float3 p:TEXCOORD0):SV_Position { return float4(p,1); }
        [shader("pixel")] float4 PSMain():SV_Target0 { return float4(1,0,0,1); }
        """;
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void rendererConfigurationAndFailedReplacementKeepTheLastValidRenderer(NativeEnvironment.Backend api) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory)) {
            renderer.configureWorldRenderer("luciora:urp", """
                {"renderScale":0.67,"translucencyMode":"tiled_oit","exposureEv":-1.5,"tonemapOperator":"aces",
                 "ambientOcclusion":0,"indirectLight":1.4,"lightShafts":2,"bloom":0.37,"shadowResolution":2048,"antiAliasing":false,"temporalAntiAliasing":true,"waterReflections":false,"waterRefraction":false,"waterInteractions":false,
                 "debugView":"roughnessF0","autoExposure":true,"sharpness":0.48,"localShadows":4,"contactShadows":true,"terrainOcclusion":false,"softParticles":false,
                 "surfaceReflections":false,"heatHaze":false,"lensEffects":false}
                """);
            for (var json : List.of("[]", "{", "{\"renderScale\":1.1}", "{\"renderScale\":0.249}", "{\"renderScale\":true}",
                                    "{\"renderScale\":1,\"renderScale\":0.5}", "{\"translucencyMode\":\"other\"}", "{\"tonemapOperator\":\"x\"}",
                                    "{\"exposureEv\":null}", "{\"ambientOcclusion\":-1}", "{\"shadowResolution\":1537}", "{\"shadowResolution\":false}", "{\"lightShafts\":2.1}", "{\"bloom\":false}",
                                    "{\"indirectLight\":-0.01}", "{\"antiAliasing\":1}", "{\"temporalAntiAliasing\":null}", "{\"waterReflections\":null}", "{\"waterRefraction\":1}", "{\"waterInteractions\":0}", "{\"debugView\":\"missing\"}", "{\"debugView\":false}", "{\"autoExposure\":0}",
                                    "{\"localShadows\":5}", "{\"sharpness\":1.1}", "{\"other\":1}"))
                assertThrows(IllegalStateException.class, () -> renderer.configureWorldRenderer("luciora:urp", json));
            assertThrows(IllegalArgumentException.class, () -> renderer.configureWorldRenderer("luciora:urp", "{}\0x"));
            for (int i = 0; i < 3; ++i) {
                device.setActiveWorldRenderer("luciora:urp");
                assertTrue(device.supportsHdrPipeline());
                assertThrows(IllegalStateException.class, () -> device.setActiveWorldRenderer("fixture:missing"));
                assertTrue(device.supportsHdrPipeline());
                device.replaceShaderPacks(List.of(renderer.initialSrpPack()));
                device.setActiveWorldRenderer("luciora:vanilla");
                assertFalse(device.supportsHdrPipeline());
            }
        }
    }

    private static void assertMirrorPixel(int expected, int actual) {
        for (int shift = 0; shift < 24; shift += 8)
            assertEquals((expected >>> shift) & 255, (actual >>> shift) & 255, 1, "SDR mirror channel " + shift);
        assertEquals(expected >>> 24, actual >>> 24);
    }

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
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void eachRendererSelectsItsOwnNativeEntityPass(NativeEnvironment.Backend api) throws Exception {
        var fog = Identifier.withDefaultNamespace("shaders/include/fog.glsl");
        String descriptor = """
            {"id":"luciora:entity","passes":[
             {"lightMode":"luciora:vanilla_forward","source":"forward.hlsl"},
             {"lightMode":"luciora:urp_forward","source":"urp.hlsl"}]}
            """;
        String forward = """
            #pragma radray_keyword_group GEOMETRY "IMMEDIATE" "INSTANCED"
            #pragma radray_keyword_group STYLE "SOLID" "CUTOUT"
            [shader("vertex")] float4 VSMain(float3 p:TEXCOORD0):SV_Position { return float4(p,1); }
            [shader("pixel")] float4 PSMain():SV_Target0 { return float4(1,0,1,1); }
            """;
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory); var vanilla = new NativeRenderPearlTest.Sources();
             var identical = new NativeRenderPearlTest.Sources(Map.of(fog, vanilla.load(fog, "include/fog.glsl")));
             var target = device.createTexture("entity include", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 1, 1, 1, 1);
             var depth = device.createTexture("entity depth", GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.D32_FLOAT, 1, 1, 1, 1);
             var view = device.createTextureView(target); var depthView = device.createTextureView(depth);
             var vb = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, vertices(DefaultVertexFormat.ENTITY.getVertexSize()));
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 1024)) {
            var pack = env.compileShaderPack(descriptor, Map.of("forward.hlsl", forward.getBytes(StandardCharsets.UTF_8),
                "urp.hlsl", forward.replace("1,0,1,1", "0,1,0,1").getBytes(StandardCharsets.UTF_8)), List.of(), directory.resolve("entity.lcsp"));
            device.replaceShaderPacks(List.of(pack));
            var entity = RenderPipelines.entity(new RenderPipelines.EntityParameters(EntityRenderPipelineVariant.SOLID, null));
            try (var original = TestPipelines.compile(device, entity, vanilla, Runnable::run).join().finishCompile()) {
                assertNotNull(original);
                assertTrue(device.supportsInstanced(entity, "entity"));
            }
            try (var compiled = TestPipelines.compile(device, entity, identical, Runnable::run).join().finishCompile()) {
                assertNotNull(compiled);
                assertFalse(device.supportsInstanced(entity, "entity"));
            }
            try (var compiled = TestPipelines.compile(device, entity, vanilla, Runnable::run).join().finishCompile()) {
                assertNotNull(compiled);
                var encoder = device.createCommandEncoder();
                var attachment = new TestRenderTarget(() -> "entity include").withColorAttachment(view, Optional.of(new Vector4f())).withDepthAttachment(depthView, OptionalDouble.of(0)).build();
                for (int stage = 0; stage < 2; ++stage) {
                    if (stage == 1) {
                        device.setActiveWorldRenderer("luciora:urp");
                        renderer.configureWorldRenderer("luciora:urp", "{\"tonemapOperator\":\"neutral\"}");
                    }
                    device.recordWorldNode(attachment, null, null, WorldFrameGraph.CLEAR | WorldFrameGraph.MAIN, () -> {
                        assertThrows(IllegalStateException.class, encoder::submit);
                        try (var pass = device.openWorldStage(attachment)) {
                            WorldRenderQueue.SOLID_FEATURES.mark(pass);
                            pass.setPipeline(compiled);
                            pass.setVertexBuffer(0, vb.slice());
                            pass.draw(6, 1, 0, 0);
                        }
                    });
                    encoder.copyTextureToBuffer(target, read, stage * 512, 0);
                }
                try (var fence = encoder.createFence()) {
                    encoder.submit();
                    assertTrue(fence.awaitCompletion(-1));
                }
                try (var mapped = read.slice().map(true, false)) {
                    var pixels = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                    assertEquals(0xffff00ff, pixels.getInt(0));
                    assertMirrorPixel(0xff00f300, pixels.getInt(512));
                }
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void urpLoadsPreviousOutputAndPreservesHdrUntilResolve(NativeEnvironment.Backend api) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var color = device.createTexture("world load", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_COPY_DST, GpuFormat.RGBA32_FLOAT, 2, 1, 1, 1);
             var depth = device.createTexture("world depth", GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.D32_FLOAT, 2, 1, 1, 1);
             var view = device.createTextureView(color); var depthView = device.createTextureView(depth);
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 512)) {
            device.setActiveWorldRenderer("luciora:urp");
            var encoder = device.createCommandEncoder();
            var target = new TestRenderTarget(() -> "HDR round trip").withColorAttachment(view).withDepthAttachment(depthView).build();
            encoder.clearColorTexture(color, new Vector4f(2.5f, -0.5f, 1.000244140625f, 0.75f));
            device.recordWorldNode(target, null, null, WorldFrameGraph.MAIN, () -> {});
            encoder.copyTextureToBuffer(color, read, 0, 0);
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            try (var mapped = read.slice().map(true, false)) {
                var pixels = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                for (int x = 0; x < 2; ++x) {
                    assertEquals(2.5f, pixels.getFloat(x * 16));
                    assertEquals(-0.5f, pixels.getFloat(x * 16 + 4));
                    assertEquals(1.0f, pixels.getFloat(x * 16 + 8));
                    assertEquals(0.75f, pixels.getFloat(x * 16 + 12));
                }
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void urpSkipsGlslOnlyDrawsWithoutAffectingVanillaOrImmediateRendering(NativeEnvironment.Backend api) throws Exception {
        var logs = new ArrayList<String>();
        var overrides = Map.of(
            Identifier.parse("minecraft:shaders/core/gui.vsh"), "#version 450\nlayout(location=0) in vec3 Position; void main(){gl_Position=vec4(Position,1.0);}",
            Identifier.parse("minecraft:shaders/core/gui.fsh"), "#version 450\nlayout(location=0) out vec4 fragColor; void main(){fragColor=vec4(0,0,0.4,1);}");
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(logs));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var overridden = new NativeRenderPearlTest.Sources(overrides); var identical = new NativeRenderPearlTest.Sources();
             var target = device.createTexture("world isolation", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_COPY_DST, GpuFormat.RGBA8_UNORM, 4, 1, 1, 1);
             var depth = device.createTexture("isolation depth", GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.D32_FLOAT, 4, 1, 1, 1);
             var depthView = device.createTextureView(depth);
             var view = device.createTextureView(target); var vb = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, vertices(16));
             var tint = NativeWorldFeaturesTest.makeUbo(device, 192, b -> b.putMat4f(new Matrix4f()).putMat4f(new Matrix4f()).putVec4(0, 1, 0, 1));
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 3 * 512)) {
            var pack = env.compileShaderPack(DESCRIPTOR, Map.of("gui.hlsl", GUI.getBytes(StandardCharsets.UTF_8)),
                                             List.of(), directory.resolve("gui.lcsp"));
            for (var source : List.of(overridden, identical))
                ShaderPackReloader.prepare(source, Set.of(), List.of(pack));
            var original = GuiPipeline.DEFAULT.pipeline();
            var registered = TestPipelines.copy(GuiPipeline.DEFAULT.pipeline()).withLocation(original.getLocation()).build();
            var lazy = TestPipelines.copy(GuiPipeline.DEFAULT.pipeline()).withLocation(Identifier.parse("fixture:lazy_gui")).build();
            var passTarget = new TestRenderTarget(() -> "isolation").withColorAttachment(view).withDepthAttachment(depthView).build();
            try (var changed = device.compilePipeline(original, passTarget.layout().subpass(0), overridden, Runnable::run).join().finishCompile();
                 var mod = device.compilePipeline(registered, passTarget.layout().subpass(0), identical, Runnable::run).join().finishCompile();
                 var dynamic = device.compilePipeline(lazy, passTarget.layout().subpass(0), identical, Runnable::run).join().finishCompile();
                 var reused = device.compilePipeline(original, passTarget.layout().subpass(0), identical, Runnable::run).join().finishCompile()) {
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
                        pass.setViewport(x, 0, 1, 1);
                        pass.enableScissor(x, 0, 4 - x, 1);
                        pass.draw(6, 1, 0, 0);
                    }
                };
                var encoder = device.createCommandEncoder();
                for (int lane = 0; lane < 2; ++lane) {
                    if (lane == 1)
                        device.setActiveWorldRenderer("luciora:urp");
                    device.recordWorldNode(passTarget, null, null, WorldFrameGraph.CLEAR | WorldFrameGraph.MAIN, () -> {
                        try (var pass = device.openWorldStage(passTarget)) {
                            draws.accept(pass);
                        }
                    });
                    encoder.copyTextureToBuffer(target, read, lane * 512, 0);
                }
                try (var pass = encoder.createRenderPass(passTarget)) {
                    draws.accept(pass);
                }
                encoder.copyTextureToBuffer(target, read, 1024, 0);
                try (var fence = encoder.createFence()) {
                    encoder.submit();
                    assertTrue(fence.awaitCompletion(-1));
                }
                int green = 0xff00ff00, blue = 0xff660000;
                int[] ordinary = {blue, green, green, green};
                int[][] expected = {ordinary, {0, 0, 0, 0}, ordinary};
                try (var mapped = read.slice().map(true, false)) {
                    var pixels = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                    for (int i = 0; i < expected.length; ++i)
                        for (int x = 0; x < expected[i].length; ++x)
                            if (i == 1)
                                assertMirrorPixel(expected[i][x], pixels.getInt(i * 512 + x * 4));
                            else
                                assertEquals(expected[i][x], pixels.getInt(i * 512 + x * 4), "pass " + i + " pixel " + x);
                }
            }
            assertTrue(logs.stream().noneMatch(line -> line.contains("VALIDATION") || line.contains("ERROR")), logs.toString());
        }
    }
}
