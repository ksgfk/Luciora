package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.framegraph.FrameGraphBuilder;
import com.mojang.blaze3d.resource.GraphicsResourceAllocator;
import com.mojang.blaze3d.resource.ResourceDescriptor;
import com.mojang.blaze3d.resource.ResourceHandle;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.client.pipeline.WorldFrameGraph;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.nio.ByteOrder;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.OptionalDouble;
import net.minecraft.client.renderer.pipeline.RenderPipelines;
import net.minecraft.resources.Identifier;
import org.joml.Vector4f;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;

@Tag("native")
class NativeWorldFrameGraphTest {
    @TempDir
    Path directory;
    private static final int USAGE = GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC |
                                     GpuTexture.USAGE_COPY_DST | GpuTexture.USAGE_TEXTURE_BINDING;

    private static ResourceHandle<GpuTexture> target(String name, GpuFormat format, FrameGraphBuilder graph, WorldFrameGraph world, LucioraGpuDevice device) {
        var descriptor = new ResourceDescriptor<GpuTexture>() {
            public GpuTexture allocate() {
                return device.createTexture(name, USAGE, format, 2, 1, 1, 1);
            }
            public void free(GpuTexture texture) {
                texture.close();
            }
        };
        var handle = graph.createInternal(name, descriptor);
        world.offerLocal(handle, descriptor, () -> device.nativeRenderer().createFrameAttachment(name, format, 2, 1));
        return handle;
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void localColorAndDepthAreSampledWhileSharedOitSurvivesExternalFence(NativeEnvironment.Backend api) throws Exception {
        var depthShader = Identifier.withDefaultNamespace("shaders/core/integrate_depth.fsh");
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory); var vanilla = new NativeRenderPearlTest.Sources();
             var override = new NativeRenderPearlTest.Sources(Map.of(depthShader, "#version 450\nvoid main(){gl_FragDepth=0.625;}"));
             var writeDepth = TestPipelines.compile(device, RenderPipelines.INTEGRATE_DEPTH, override, Runnable::run).join().finishCompile();
             var sampleDepth = TestPipelines.compile(device, RenderPipelines.INTEGRATE_DEPTH, vanilla, Runnable::run).join().finishCompile();
             var sampleColor = device.compilePipeline(RenderPipelines.TRACY_BLIT, RenderPassLayout.simple("bounds", GpuFormat.RGBA32_FLOAT).subpass(0), vanilla, Runnable::run).join().finishCompile();
             var color = device.createTexture("main", USAGE, GpuFormat.RGBA32_FLOAT, 2, 1, 1, 1);
             var depth = device.createTexture("MainDepth", USAGE, GpuFormat.D32_FLOAT, 2, 1, 1, 1);
             var mainView = device.createTextureView(color); var depthView = device.createTextureView(depth);
             var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty());
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 4096)) {
            assertNotNull(writeDepth);
            assertNotNull(sampleDepth);
            assertNotNull(sampleColor);
            var graph = new FrameGraphBuilder();
            var world = new WorldFrameGraph(graph);
            var encoder = device.createCommandEncoder();
            var main = graph.importExternal("main", color);
            var sink = graph.importExternal("readback", read);
            var bounds = target("bounds", GpuFormat.RGBA32_FLOAT, graph, world, device);
            var shared = target("transmittance", GpuFormat.RGBA32_FLOAT, graph, world, device);
            var localDepth = target("water patch", GpuFormat.D32_FLOAT, graph, world, device);
            var before = graph.addPass("external writer");
            var initial = before.readsAndWrites(shared);
            before.executes(() -> encoder.clearColorTexture(initial.get(), new Vector4f(0.125f, 0, 0, 1)));
            var stage = world.stage("main", () -> graph.addPass("luciora_world"));
            var drawn = world.writeMain(stage, main, () -> stage.readsAndWrites(main));
            var coeff = stage.readsAndWrites(initial);
            var input = stage.readsAndWrites(bounds);
            var patch = stage.readsAndWrites(localDepth);
            var stages = world.append(stage, () -> {
                assertTrue((((NativeTexture)input.get()).flags() & NativeTexture.FRAME_LOCAL) != 0);
                assertTrue((((NativeTexture)patch.get()).flags() & NativeTexture.FRAME_LOCAL) != 0);
                assertEquals(0, ((NativeTexture)coeff.get()).flags() & NativeTexture.FRAME_LOCAL);
                encoder.clearColorTexture(input.get(), new Vector4f(0.75f, 0.5f, 0.25f, 1));
                try (var boundsView = device.createTextureView(input.get()); var patchView = device.createTextureView(patch.get())) {
                    var descriptor = new TestRenderTarget(() -> "private bounds").withColorAttachment(mainView, Optional.empty()).build();
                    try (var pass = encoder.createRenderPass(descriptor)) {
                        pass.setPipeline(sampleColor);
                        pass.setUniform("InSampler", boundsView, sampler);
                        pass.draw(3, 1, 0, 0);
                    }
                    encoder.copyTextureToTexture(drawn.get(), coeff.get(), 0, 0, 0, 0, 0, 1, 1);
                    try (var pass = encoder.createRenderPass(new TestRenderTarget(() -> "resource pack water patch")
                                                                 .withDepthAttachment(patchView, OptionalDouble.of(0))
                                                                 .build())) {
                        pass.setPipeline(writeDepth);
                        pass.draw(3, 1, 0, 0);
                    }
                    try (var pass = encoder.createRenderPass(new TestRenderTarget(() -> "read water patch")
                                                                 .withDepthAttachment(depthView, OptionalDouble.of(0))
                                                                 .build())) {
                        pass.setPipeline(sampleDepth);
                        pass.setUniform("InSampler", patchView, sampler);
                        pass.draw(3, 1, 0, 0);
                    }
                }
            });
            stage.executes(stages);
            var after = graph.addPass("external reader");
            after.reads(drawn);
            after.reads(coeff);
            var destination = after.readsAndWrites(sink);
            after.executes(() -> {
                for (int batch = 0; batch < 2; ++batch) {
                    encoder.copyTextureToBuffer(drawn.get(), destination.get(), batch * 1536, 0);
                    encoder.copyTextureToBuffer(coeff.get(), destination.get(), batch * 1536 + 512, 0);
                    encoder.copyTextureToBuffer(depth, destination.get(), batch * 1536 + 1024, 0);
                    try (var fence = encoder.createFence()) {
                        encoder.submit();
                        assertTrue(fence.awaitCompletion(-1));
                    }
                }
            });
            var acquired = new ArrayList<String>();
            graph.execute(GraphicsResourceAllocator.UNPOOLED, new FrameGraphBuilder.Inspector() {
                @Override
                public void beforeExecutePass(String name) {
                    if (name.equals("external writer"))
                        world.bindLocalAttachments();
                }
                @Override
                public void acquireResource(String name) {
                    acquired.add(name);
                }
            });
            assertEquals(List.of("transmittance"), acquired);
            try (var mapped = read.slice().map(true, false)) {
                var pixels = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                float[] expected = {0.75f, 0.5f, 0.25f, 1};
                for (int batch = 0; batch < 2; ++batch) {
                    int base = batch * 1536;
                    for (int c = 0; c < 4; ++c) {
                        assertEquals(expected[c], pixels.getFloat(base + 4 * c));
                        assertEquals(expected[c], pixels.getFloat(base + 16 + 4 * c));
                        assertEquals(expected[c], pixels.getFloat(base + 512 + 4 * c));
                    }
                    assertEquals(0.125f, pixels.getFloat(base + 528));
                    assertEquals(0.625f, pixels.getFloat(base + 1024));
                    assertEquals(0.625f, pixels.getFloat(base + 1028));
                }
            }
        }
    }
}
