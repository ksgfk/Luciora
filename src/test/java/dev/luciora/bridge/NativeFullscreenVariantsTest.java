package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuSampler;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.harness.catalog.VanillaPipelineCatalog;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Path;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.OptionalDouble;
import java.util.Set;
import java.util.function.IntUnaryOperator;
import org.joml.Matrix4f;
import org.joml.Vector4f;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;
import org.slf4j.LoggerFactory;

@Tag("native")
class NativeFullscreenVariantsTest {
    private static final int SIZE = 16;
    private static final int PIXELS = SIZE * SIZE;
    private static final int STRIDE = PIXELS * 16;
    private static final float CLEAR_DEPTH = 0.125f;
    @TempDir
    Path directory;

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void standaloneRenderPearlPassesMatchGlslOutsideWorldCollection(NativeEnvironment.Backend api) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), LoggerFactory.getLogger("fullscreen"));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory); var vanilla = new NativeRenderPearlTest.Sources();
             var incoming = texture(renderer, x -> (x % 3 == 0 ? 0 : 0x60000040) | 0x00102000);
             var bounds = texture(renderer, x -> 0xc080e010);
             var accumulated = texture(renderer, x -> switch (x % 3) { case 0 -> 0; case 1 -> 0x00100804; default -> 0x40402010; });
             var coefficients = texture(renderer, x -> x % 3 == 2 ? 0x08201070 : 0);
             var zeros = texture(renderer, x -> 0);
             var incomingView = device.createTextureView(incoming); var boundsView = device.createTextureView(bounds);
             var accumulatedView = device.createTextureView(accumulated); var coeffView = device.createTextureView(coefficients); var zeroView = device.createTextureView(zeros);
             var projection = NativeWorldFeaturesTest.makeUbo(device, 64, b -> b.putMat4f(new Matrix4f().translation(0, 0, 0.5f)));
             var lighting = NativeWorldFeaturesTest.makeUbo(device, 96, b -> b.putVec4(0.8f, 0.6f, 0.3f, 0.02f).putVec4(0.3f, 0.4f, 0, 0).putVec4(1, 0.7f, 0.2f, 0).putVec4(0.4f, 0.7f, 1, 0).putVec4(0.07f, 0.1f, 0.14f, 0).putVec4(0.9f, 0.2f, 0.4f, 0));
             var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty())) {
            var names = Set.of("TRACY_BLIT", "BLIT_DEPTH_BOUNDS", "INTEGRATE_DEPTH", "OIT_COMPOSITE", "OIT_DEPTH_BOUNDS_CULL", "LIGHTMAP");
            var seen = new HashSet<String>();
            var images = Map.of("InSampler", incomingView, "DepthBoundsSampler", boundsView, "AccumulateSampler", accumulatedView, "Bins0", coeffView, "Bins1", zeroView);
            for (var entry : VanillaPipelineCatalog.create().entries()) {
                String name = entry.names().getFirst();
                if (names.contains(name)) {
                    compare(name, entry.pipeline(), device, vanilla, images, sampler, projection, lighting);
                    seen.add(name);
                }
            }
            assertEquals(names, seen);
        }
    }

    private static NativeTexture texture(NativeRenderer renderer, IntUnaryOperator rgba) {
        var data = ByteBuffer.allocate(PIXELS * 4).order(ByteOrder.LITTLE_ENDIAN);
        for (int i = 0; i < PIXELS; ++i)
            data.putInt(rgba.applyAsInt(i % SIZE));
        var texture = renderer.createTexture(SIZE, SIZE, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT);
        texture.upload(0, 0, 0, SIZE, SIZE, data.array());
        return texture;
    }

    private static void compare(String name, RenderPipeline pipeline, LucioraGpuDevice device, NativeRenderPearlTest.Sources vanilla,
                                Map<String, GpuTextureView> images, GpuSampler sampler, GpuBuffer projection, GpuBuffer lightmap) {
        var fragment = pipeline.getShaders().get(ShaderType.FRAGMENT);
        boolean hasColor = !pipeline.getColorTargetStates().isEmpty(), hasDepth = pipeline.getDepthStencilState() != null;
        var format = hasColor ? TestPipelines.subpass(pipeline).renderPassLayout().attachmentFormats().get(TestPipelines.subpass(pipeline).colorAttachments().getByte(0)) : GpuFormat.RGBA8_UNORM;
        int usage = GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC;
        try (var glsl = new NativeRenderPearlTest.Sources(Map.of(fragment.withPrefix("shaders/").withSuffix(ShaderType.FRAGMENT.getExtension()), vanilla.getShader(fragment, ShaderType.FRAGMENT) + "\n// reference\n"));
             var color = device.createTexture(name, usage, format, SIZE, SIZE, 1, 1); var colorView = device.createTextureView(color);
             var depth = device.createTexture(name, usage, GpuFormat.D32_FLOAT, SIZE, SIZE, 1, 1); var depthView = device.createTextureView(depth);
             var read = device.createBuffer(null, GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, STRIDE * 4)) {
            var encoder = device.createCommandEncoder();
            var desc = new TestRenderTarget(() -> name);
            if (hasColor)
                desc.withColorAttachment(colorView, Optional.of(new Vector4f(0)));
            if (hasDepth)
                desc.withDepthAttachment(depthView, OptionalDouble.of(CLEAR_DEPTH));
            var slots = TestPipelines.subpass(pipeline).inputAttachments();
            var inputNames = List.of("DepthBoundsSampler", "AccumulateSampler", "Bins0", "Bins1");
            for (int slot = 0; slot < slots.size(); ++slot)
                if (slots.getByte(slot) >= 0)
                    desc.withInputAttachment(slot, images.get(inputNames.get(slot)));
            var target = desc.build();
            for (int lane = 0; lane < 2; ++lane) {
                try (var program = device.compilePipeline(pipeline, target.layout().subpass(0), lane == 0 ? glsl : vanilla, Runnable::run).join().finishCompile();
                     var pass = encoder.createRenderPass(target)) {
                    assertNotNull(program, name);
                    pass.setPipeline(program);
                    pass.setUniform("Projection", projection);
                    pass.setUniform("LightmapInfo", lightmap);
                    pass.setUniform("InSampler", images.get("InSampler"), sampler);
                    for (int slot = 0; slot < slots.size(); ++slot)
                        if (slots.getByte(slot) >= 0)
                            pass.setUniform(inputNames.get(slot), images.get(inputNames.get(slot)));
                    pass.draw(3, 1, 0, 0);
                }
                if (hasColor)
                    encoder.copyTextureToBuffer(color, read, (2 * lane) * STRIDE, 0);
                if (hasDepth)
                    encoder.copyTextureToBuffer(depth, read, (2 * lane + 1) * STRIDE, 0);
            }
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            try (var mapped = read.slice().map(true, false)) {
                var bytes = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                boolean wrote = false;
                if (hasColor) {
                    for (int i = 0; i < PIXELS * 4; ++i) {
                        float a = format == GpuFormat.RGBA32_FLOAT ? bytes.getFloat(4 * i) : Byte.toUnsignedInt(bytes.get(i)) / 255f;
                        float b = format == GpuFormat.RGBA32_FLOAT ? bytes.getFloat(2 * STRIDE + 4 * i) : Byte.toUnsignedInt(bytes.get(2 * STRIDE + i)) / 255f;
                        assertEquals(a, b, format == GpuFormat.RGBA32_FLOAT ? 0.00002f : 2f / 255, name + " color " + i);
                        wrote |= a != 0;
                    }
                }
                if (hasDepth) {
                    for (int i = 0; i < PIXELS; ++i) {
                        float a = bytes.getFloat(STRIDE + i * 4);
                        assertEquals(a, bytes.getFloat(3 * STRIDE + i * 4), 0.00002f, name + " depth " + i);
                        wrote |= a != CLEAR_DEPTH;
                    }
                    float first = bytes.getFloat(STRIDE);

                    if (name.equals("INTEGRATE_DEPTH") || name.equals("OIT_COMPOSITE"))
                        assertEquals(CLEAR_DEPTH, first);
                }
                assertTrue(wrote, name);
            }
        }
    }
}
