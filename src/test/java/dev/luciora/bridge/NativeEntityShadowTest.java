package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.vertex.DefaultVertexFormat;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.pipeline.IndexType;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.client.pipeline.WorldFrameGraph;
import dev.luciora.client.pipeline.WorldRenderQueue;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.world.ParticleFastTrack;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.OptionalDouble;
import java.util.concurrent.Executors;
import java.util.function.Consumer;
import java.util.function.Function;
import net.minecraft.client.particle.SingleQuadParticle;
import net.minecraft.client.renderer.oit.OitStage;
import net.minecraft.client.renderer.pipeline.RenderPipelines;
import org.joml.Matrix4f;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;

@Tag("native")
class NativeEntityShadowTest {
    private static final int WIDTH = 4, HEIGHT = 2;
    private static final int QUAD_RGBA = 0x80c08040;
    private static final float QUAD_Z = 0.21875f;
    private static final int READBACK_STRIDE = 512;

    @TempDir
    Path directory;

    private static ByteBuffer quadVertices(boolean particle) {
        int stride = (particle ? DefaultVertexFormat.PARTICLE : DefaultVertexFormat.ENTITY).getVertexSize();
        var vertices = ByteBuffer.allocateDirect(4 * stride).order(ByteOrder.nativeOrder());
        int[][] uv = {{0, 0}, {0, 1}, {1, 1}, {1, 0}};
        for (int corner = 0; corner < uv.length; ++corner) {
            int u = uv[corner][0], v = uv[corner][1];
            vertices.position(corner * stride);
            vertices.putFloat(2 * u - 1).putFloat(1 - 2 * v).putFloat(QUAD_Z);
            if (particle)
                vertices.putFloat(u).putFloat(v).putInt(QUAD_RGBA).putInt(0);
            else
                vertices.putInt(QUAD_RGBA).putFloat(u).putFloat(v);
        }
        return vertices.clear();
    }

    private static void drawBoth(RenderPass pass, GpuBuffer vertices, GpuBuffer indices, boolean particle) {
        pass.enableScissor(0, 0, WIDTH / 2, HEIGHT);
        pass.setVertexBuffer(0, vertices.slice());
        pass.setIndexBuffer(indices, IndexType.SHORT);
        pass.drawIndexed(6, 1, 0, 0, 0);

        pass.enableScissor(WIDTH / 2, 0, WIDTH / 2, HEIGHT);
        var tape = LucioraGpuDevice.activeTape(pass);
        long offset = tape.reserveInstanceUpload(56, 8);
        var bytes = tape.instanceUploadSlice(offset, 56);
        if (particle) {
            float[] quad = {0, 0, QUAD_Z, 0, 0, 0, 1, 1, 0, 1, 0, 1};
            ParticleFastTrack.packParticlesToSegment(quad, new int[] {0x804080c0, 0}, 1, bytes, 0);
            assertTrue(LucioraGpuDevice.recordInstancedGeometry(pass, "particle", offset, 1, 56, new int[] {1}, new int[] {0}, new int[] {1}, 1));
            return;
        }
        drawShadowInstance(pass, offset, bytes, QUAD_RGBA);
    }

    private static void drawShadowInstance(RenderPass pass, long offset, MemorySegment bytes, int rgba) {
        float[] quad = {-1, 1, QUAD_Z, 0, 2, 0, 0, 1, 0, -2, 0, 0, 1};
        MemorySegment.copy(quad, 0, bytes, ValueLayout.JAVA_FLOAT, 0, quad.length);
        bytes.set(ValueLayout.JAVA_INT, 52, rgba);
        assertTrue(LucioraGpuDevice.recordInstancedGeometry(pass, "shadow", offset, 1, 56,
                                                            new int[] {2}, new int[] {0}, new int[] {1}, 1));
    }

    private static GpuTexture target(LucioraGpuDevice device, String label, GpuFormat format) {
        return device.createTexture(label, GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_TEXTURE_BINDING | GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_COPY_DST,
                                    format, WIDTH, HEIGHT, 1, 1);
    }

    private static void checkPixels(ByteBuffer pixels, int attachment, GpuFormat format, float[] expected, float tolerance) {
        int componentBytes = switch (format) {
            case RGBA8_UNORM -> 1;
            case RGBA16_FLOAT -> 2;
            case RGBA32_FLOAT -> 4;
            default -> throw new AssertionError(format);
        };
        for (int pixel = 0; pixel < WIDTH * HEIGHT; ++pixel) {
            for (int channel = 0; channel < 4; ++channel) {
                int offset = attachment * READBACK_STRIDE + (4 * pixel + channel) * componentBytes;
                float actual = switch (componentBytes) {
                    case 1 -> Byte.toUnsignedInt(pixels.get(offset)) / 255f;
                    case 2 -> Float.float16ToFloat(pixels.getShort(offset));
                    default -> pixels.getFloat(offset);
                };
                assertEquals(expected[channel], actual, tolerance, "attachment " + attachment + ", pixel " + pixel + ", channel " + channel);
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void immediateAndInstancedShadowsMatchVanillaForwardAndBinnedOutputs(NativeEnvironment.Backend api) throws Exception {
        checkWorldStages(api, false);
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void immediateAndInstancedParticlesMatchVanillaForwardAndBinnedOutputs(NativeEnvironment.Backend api) throws Exception {
        checkWorldStages(api, true);
    }

    private void checkWorldStages(NativeEnvironment.Backend api, boolean particle) throws Exception {
        var logs = new ArrayList<String>();
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(logs));
             var runtime = env.createRuntime();
             var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var sources = new NativeRenderPearlTest.Sources();
             var executor = Executors.newSingleThreadExecutor();
             var color = target(device, "shadow forward", GpuFormat.RGBA8_UNORM);
             var accumulated = target(device, "ordered shadow HDR", GpuFormat.RGBA16_FLOAT);
             var depth = device.createTexture("shadow depth", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_DST, GpuFormat.D32_FLOAT, WIDTH, HEIGHT, 1, 1);
             var white = device.createTexture("white", GpuTexture.USAGE_COPY_DST | GpuTexture.USAGE_TEXTURE_BINDING, GpuFormat.RGBA8_UNORM, 1, 1, 1, 1);
             var colorView = device.createTextureView(color);
             var accumulatedView = device.createTextureView(accumulated); var depthView = device.createTextureView(depth);
             var whiteView = device.createTextureView(white);
             var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty());
             var projection = NativeWorldFeaturesTest.makeUbo(device, 64, b -> b.putMat4f(new Matrix4f().translation(0, 0, 0.28125f)));
             var transforms = NativeWorldFeaturesTest.makeUbo(device, 192, b -> b.putMat4f(new Matrix4f()).putMat4f(new Matrix4f()).putVec4(1, 1, 1, 1).putVec3(0, 0, 0));
             var fog = NativeWorldFeaturesTest.makeUbo(device, 48, b -> b.putVec4(0, 0, 0, 0).putFloat(100).putFloat(200).putFloat(100).putFloat(200).putFloat(100).putFloat(200));
             var vertices = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, quadVertices(particle));
             var indices = device.createBuffer(null, GpuBuffer.USAGE_INDEX, ByteBuffer.allocateDirect(12).order(ByteOrder.nativeOrder()).putShort((short)0).putShort((short)1).putShort((short)2).putShort((short)2).putShort((short)3).putShort((short)0).flip());
             var readback = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 4 * READBACK_STRIDE)) {
            var encoder = device.createCommandEncoder();
            encoder.writeToTexture(white, ByteBuffer.allocateDirect(4).putInt(-1).flip(), 0, 0, 0, 0, 1, 1);
            var forwardPipeline = particle ? SingleQuadParticle.Layer.TRANSLUCENT.pipelineProvider().apply(null) : RenderPipelines.entityShadow(null);
            Function<OitStage, RenderPipeline> oit = particle ? SingleQuadParticle.Layer.TRANSLUCENT.pipelineProvider() : RenderPipelines::entityShadow;
            var main = new TestRenderTarget(() -> "shadow world").withColorAttachment(colorView).withDepthAttachment(depthView).build();
            Consumer<RenderPass> defaults = pass -> {
                pass.setUniform("Projection", projection);
                pass.setUniform("DynamicTransforms", transforms);
                pass.setUniform("Sampler0", whiteView, sampler);
                if (particle)
                    pass.setUniform("Sampler2", whiteView, sampler);
                pass.setUniform("Fog", fog);
            };
            try (var forward = TestPipelines.compile(device, forwardPipeline, sources, executor).join().finishCompile()) {
                assertTrue(device.supportsInstanced(forwardPipeline, particle ? "particle" : "shadow"));
                device.recordWorldNode(main, null, null, WorldFrameGraph.CLEAR | WorldFrameGraph.MAIN, () -> {
                    try (var pass = device.openWorldStage(main)) {
                        pass.setPipeline(forward);
                        defaults.accept(pass);
                        drawBoth(pass, vertices, indices, particle);
                    }
                });
            }
            encoder.copyTextureToBuffer(color, readback, 0, 0);
            try (var stage0 = TestPipelines.compile(device, oit.apply(OitStage.DEPTH_BOUNDS), sources, executor).join().finishCompile();
                 var stage1 = TestPipelines.compile(device, oit.apply(OitStage.TRANSMITTANCE), sources, executor).join().finishCompile();
                 var stage2 = TestPipelines.compile(device, oit.apply(OitStage.ACCUMULATE), sources, executor).join().finishCompile()) {
                var programs = List.of(stage0, stage1, stage2);
                OffscreenOitWorld.record(device, main, (stage, pass) -> {
                    defaults.accept(pass);
                    WorldRenderQueue.TRANSLUCENT_BEFORE_TERRAIN.mark(pass, stage);
                    pass.setPipeline(programs.get(stage.ordinal()));
                    drawBoth(pass, vertices, indices, particle);
                });
            }
            encoder.copyTextureToBuffer(color, readback, READBACK_STRIDE, 0);
            if (!particle) {
                Consumer<RenderPass> orderedDraws = pass -> {
                    pass.setUniform("Projection", projection);
                    pass.setUniform("DynamicTransforms", transforms);
                    pass.setUniform("Sampler0", whiteView, sampler);
                    pass.setUniform("Fog", fog);
                    var tape = LucioraGpuDevice.activeTape(pass);
                    long first = tape.reserveInstanceUpload(112, 8);
                    WorldRenderQueue.TRANSLUCENT_BEFORE_TERRAIN.mark(pass);
                    drawShadowInstance(pass, first, tape.instanceUploadSlice(first, 56), 0x800000ff);
                    pass.setVertexBuffer(0, vertices.slice());
                    pass.setIndexBuffer(indices, IndexType.SHORT);
                    pass.drawIndexed(6, 1, 0, 0, 0);
                    drawShadowInstance(pass, first + 56, tape.instanceUploadSlice(first + 56, 56), 0x80ff0000);
                };
                for (var view : List.of(colorView, accumulatedView)) {
                    var target = new TestRenderTarget(() -> "ordered shadows")
                                     .withColorAttachment(view)
                                     .withDepthAttachment(depthView)
                                     .build();
                    try (var compiled = device.compilePipeline(forwardPipeline, target.layout().subpass(0), sources, Runnable::run).join().finishCompile()) {
                        device.recordWorldNode(target, null, null, WorldFrameGraph.CLEAR | WorldFrameGraph.MAIN, () -> {
                            try (var pass = device.openWorldStage(target)) {
                                pass.setPipeline(compiled);
                                orderedDraws.accept(pass);
                            }
                        });
                    }
                    encoder.copyTextureToBuffer(view.texture(), readback, (view == colorView ? 2 : 3) * READBACK_STRIDE, 0);
                }
            }
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }

            float alpha = 128f / 255f;
            float[] forward = {64f / 255f * alpha, 128f / 255f * alpha, 192f / 255f * alpha, alpha};
            try (var mapped = readback.slice().map(true, false)) {
                var pixels = mapped.data().order(ByteOrder.nativeOrder());
                checkPixels(pixels, 0, GpuFormat.RGBA8_UNORM, forward, 1f / 255);
                checkPixels(pixels, 1, GpuFormat.RGBA8_UNORM, forward, 2f / 255);
                if (!particle) {
                    float middle = alpha * (1 - alpha), first = middle * (1 - alpha);
                    float[] ordered = {first + middle * 64 / 255, middle * 128 / 255, alpha + middle * 192 / 255, alpha + middle + first};
                    checkPixels(pixels, 2, GpuFormat.RGBA8_UNORM, ordered, 2f / 255);
                    checkPixels(pixels, 3, GpuFormat.RGBA16_FLOAT, ordered, 0.001f);
                }
            }
            assertTrue(logs.stream().noneMatch(line -> line.contains("VALIDATION") || line.contains("ERROR")), logs.toString());
        }
    }
}
