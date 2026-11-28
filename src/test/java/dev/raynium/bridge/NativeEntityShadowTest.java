package dev.raynium.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.vertex.DefaultVertexFormat;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.IndexType;
import com.mojang.renderpearl.api.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import dev.raynium.client.pipeline.WorldDrawMetadata;
import dev.raynium.client.world.ParticleFastTrack;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;
import java.util.OptionalDouble;
import java.util.concurrent.Executors;
import java.util.function.Consumer;
import net.minecraft.client.renderer.RenderPipelines;
import org.joml.Matrix4f;
import org.joml.Vector4f;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.EnumSource;

@Tag("native")
class NativeEntityShadowTest {
    private static final int WIDTH = 4, HEIGHT = 2;
    private static final int QUAD_RGBA = 0x80c08040;
    private static final float QUAD_Z = 0.21875f;
    private static final int READBACK_STRIDE = 512;

    @TempDir Path directory;

    private static ByteBuffer quadVertices(boolean particle) {
        int stride = (particle ? DefaultVertexFormat.PARTICLE : DefaultVertexFormat.ENTITY).getVertexSize();
        var vertices = ByteBuffer.allocateDirect(4 * stride).order(ByteOrder.nativeOrder());
        int[][] uv = {{0, 0}, {0, 1}, {1, 1}, {1, 0}};
        for (int corner = 0; corner < uv.length; ++corner) {
            int u = uv[corner][0], v = uv[corner][1];
            vertices.position(corner * stride);
            vertices.putFloat(2 * u - 1).putFloat(1 - 2 * v).putFloat(QUAD_Z);
            if (particle) vertices.putFloat(u).putFloat(v).putInt(QUAD_RGBA).putInt(0);
            else vertices.putInt(QUAD_RGBA).putFloat(u).putFloat(v);
        }
        return vertices.clear();
    }

    private static void drawBoth(RenderPass pass, GpuBuffer vertices, GpuBuffer indices, boolean particle) {
        pass.enableScissor(0, 0, WIDTH / 2, HEIGHT);
        pass.setVertexBuffer(0, vertices.slice());
        pass.setIndexBuffer(indices, IndexType.SHORT);
        pass.drawIndexed(6, 1, 0, 0, 0);

        pass.enableScissor(WIDTH / 2, 0, WIDTH / 2, HEIGHT);
        var tape = RayniumGpuDevice.activeTape(pass);
        long offset = tape.reserveInstanceUpload(56, 8);
        var bytes = tape.instanceUploadSlice(offset, 56);
        if (particle) {
            float[] quad = {0, 0, QUAD_Z, 0, 0, 0, 1, 1, 0, 1, 0, 1};
            ParticleFastTrack.packParticlesToSegment(quad, new int[] {0x804080c0, 0}, 1, bytes, 0);
            assertTrue(RayniumGpuDevice.recordInstancedGeometry(pass, "particle", offset, 1, 56, new int[] {1}, new int[] {0}, new int[] {1}, 1));
            return;
        }
        drawShadowInstance(pass, offset, bytes, QUAD_RGBA);
    }

    private static void drawShadowInstance(RenderPass pass, long offset, MemorySegment bytes, int rgba) {
        float[] quad = {-1, 1, QUAD_Z, 0, 2, 0, 0, 1, 0, -2, 0, 0, 1};
        MemorySegment.copy(quad, 0, bytes, ValueLayout.JAVA_FLOAT, 0, quad.length);
        bytes.set(ValueLayout.JAVA_INT, 52, rgba);
        assertTrue(RayniumGpuDevice.recordInstancedGeometry(pass, "shadow", offset, 1, 56,
                                                           new int[] {2}, new int[] {0}, new int[] {1}, 1));
    }

    private static GpuTexture target(RayniumGpuDevice device, String label, GpuFormat format) {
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
    @EnumSource(NativeEnvironment.Backend.class)
    void immediateAndInstancedShadowsMatchVanillaForwardAndWaveletOutputs(NativeEnvironment.Backend api) throws Exception {
        checkWorldStages(api, false);
    }

    @ParameterizedTest
    @EnumSource(NativeEnvironment.Backend.class)
    void immediateAndInstancedParticlesMatchVanillaForwardAndWaveletOutputs(NativeEnvironment.Backend api) throws Exception {
        checkWorldStages(api, true);
    }

    private void checkWorldStages(NativeEnvironment.Backend api, boolean particle) throws Exception {
        var logs = new ArrayList<String>();
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(logs));
             var runtime = env.createRuntime();
             var renderer = runtime.createSrpRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new RayniumGpuDevice(runtime, renderer, true, directory);
             var sources = new NativeRenderPearlTest.Sources();
             var executor = Executors.newSingleThreadExecutor();
             var color = target(device, "shadow forward", GpuFormat.RGBA8_UNORM);
             var bounds = target(device, "shadow bounds", GpuFormat.RGBA32_FLOAT);
             var coeff0 = target(device, "shadow coeff0", GpuFormat.RGBA16_FLOAT);
             var coeff1 = target(device, "shadow coeff1", GpuFormat.RGBA16_FLOAT);
             var accumulated = target(device, "shadow accumulation", GpuFormat.RGBA16_FLOAT);
             var depth = device.createTexture("shadow depth", GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.D32_FLOAT, WIDTH, HEIGHT, 1, 1);
             var white = device.createTexture("white", GpuTexture.USAGE_COPY_DST | GpuTexture.USAGE_TEXTURE_BINDING, GpuFormat.RGBA8_UNORM, 1, 1, 1, 1);
             var colorView = device.createTextureView(color); var boundsView = device.createTextureView(bounds);
             var coeff0View = device.createTextureView(coeff0); var coeff1View = device.createTextureView(coeff1);
             var accumulatedView = device.createTextureView(accumulated); var depthView = device.createTextureView(depth);
             var whiteView = device.createTextureView(white);
             var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty());
             var projection = NativeWorldFeaturesTest.makeUbo(device, 64, b -> b.putMat4f(new Matrix4f().translation(0, 0, 0.28125f)));
             var transforms = NativeWorldFeaturesTest.makeUbo(device, 192, b -> b.putMat4f(new Matrix4f()).putMat4f(new Matrix4f()).putVec4(1, 1, 1, 1).putVec3(0, 0, 0));
             var fog = NativeWorldFeaturesTest.makeUbo(device, 48, b -> b.putVec4(0, 0, 0, 0).putFloat(100).putFloat(200).putFloat(100).putFloat(200).putFloat(100).putFloat(200));
             var vertices = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, quadVertices(particle));
             var indices = device.createBuffer(null, GpuBuffer.USAGE_INDEX, ByteBuffer.allocateDirect(12).order(ByteOrder.nativeOrder())
                 .putShort((short)0).putShort((short)1).putShort((short)2).putShort((short)2).putShort((short)3).putShort((short)0).flip());
             var readback = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 12 * READBACK_STRIDE)) {
            var encoder = device.createCommandEncoder();
            encoder.writeToTexture(white, ByteBuffer.allocateDirect(4).putInt(-1).flip(), 0, 0, 0, 0, 1, 1);
            var zero = new Vector4f(0);
            var forwardPipeline = particle ? RenderPipelines.TRANSLUCENT_PARTICLE : RenderPipelines.ENTITY_SHADOW;
            var oit = particle ? RenderPipelines.OIT_PARTICLE : RenderPipelines.OIT_ENTITY_SHADOW;
            List<RenderPipeline> stages = List.of(forwardPipeline, oit.depthBoundsPipeline(), oit.transmittancePipeline(), oit.accumulatePipeline());
            List<GpuTexture> outputs = List.of(color, bounds, coeff0, coeff1, accumulated);
            for (var stage : stages) {
                var descriptor = RenderPassDescriptor.builder(stage.getLocation()::toString).withDepthAttachment(depthView, OptionalDouble.of(0));
                if (stage == forwardPipeline) {
                    descriptor.withColorAttachment(colorView, Optional.of(zero));
                } else if (stage == oit.depthBoundsPipeline()) {
                    descriptor.withColorAttachment(boundsView, Optional.of(new Vector4f(-Float.MAX_VALUE, 0, 0, 0)));
                } else if (stage == oit.transmittancePipeline()) {
                    // Include the extents of other geometry: this fragment falls halfway through the interval.
                    encoder.clearColorTexture(bounds, new Vector4f(-0.125f, 0.25f, 0.5f, 0));
                    descriptor.withColorAttachment(coeff0View, Optional.of(new Vector4f((float)Math.log(2), 0, 0, 0)));
                    descriptor.withColorAttachment(coeff1View, Optional.of(zero));
                } else {
                    descriptor.withColorAttachment(accumulatedView, Optional.of(zero));
                }
                try (var compiled = device.compilePipeline(stage, sources, executor).join().finishCompile();
                     var pass = encoder.createRenderPass(descriptor.build())) {
                    assertTrue(device.supportsInstanced(stage, particle ? "particle" : "shadow"), stage.getLocation().toString());
                    pass.setPipeline(compiled);
                    pass.setUniform("Projection", projection.slice());
                    pass.setUniform("DynamicTransforms", transforms.slice());
                    pass.setUniform("Sampler0", whiteView, sampler);
                    if (particle) pass.setUniform("Sampler2", whiteView, sampler);
                    if (stage == forwardPipeline || stage == oit.accumulatePipeline()) pass.setUniform("Fog", fog.slice());
                    if (stage == oit.transmittancePipeline() || stage == oit.accumulatePipeline()) pass.setUniform("DepthBoundsSampler", boundsView, sampler);
                    if (stage == oit.accumulatePipeline()) {
                        pass.setUniform("Coeff0", coeff0View, sampler);
                        pass.setUniform("Coeff1", coeff1View, sampler);
                    }
                    drawBoth(pass, vertices, indices, particle);
                }
                if (stage == oit.depthBoundsPipeline()) encoder.copyTextureToBuffer(bounds, readback, READBACK_STRIDE, () -> {}, 0);
            }
            for (int i : new int[] {0, 2, 3, 4}) encoder.copyTextureToBuffer(outputs.get(i), readback, i * READBACK_STRIDE, () -> {}, 0);
            if (!particle) {
                var area = new RenderPass.RenderArea(0, 0, WIDTH, HEIGHT);
                var domain = MaterialTag.intern(renderer, "raynium:domain", "raynium:shadow");
                var overlay = MaterialTag.intern(renderer, "raynium:domain", "fixture:overlay");
                try (var compiled = device.compilePipeline(forwardPipeline, sources, Runnable::run).join().finishCompile()) {
                    Consumer<RenderPass> orderedDraws = pass -> {
                        pass.setPipeline(compiled);
                        pass.setUniform("Projection", projection);
                        pass.setUniform("DynamicTransforms", transforms);
                        pass.setUniform("Sampler0", whiteView, sampler);
                        pass.setUniform("Fog", fog);
                        var tape = RayniumGpuDevice.activeTape(pass);
                        long first = tape.reserveInstanceUpload(112, 8);
                        tape.setWorldDrawMetadata(new WorldDrawMetadata(5, 1, List.of()));
                        drawShadowInstance(pass, first, tape.instanceUploadSlice(first, 56), 0x800000ff);
                        tape.setWorldDrawMetadata(new WorldDrawMetadata(7, 2, List.of(overlay)));
                        pass.setVertexBuffer(0, vertices.slice());
                        pass.setIndexBuffer(indices, IndexType.SHORT);
                        pass.drawIndexed(6, 1, 0, 0, 0);
                        tape.setWorldDrawMetadata(new WorldDrawMetadata(9, 1, List.of()));
                        drawShadowInstance(pass, first + 56, tape.instanceUploadSlice(first + 56, 56), 0x80ff0000);
                    };
                    assertThrows(IllegalStateException.class, () -> device.collectWorldDraws(area, pass -> {
                        orderedDraws.accept(pass);
                        throw new IllegalStateException("discard this collection");
                    }));
                    var stream = device.collectWorldDraws(area, orderedDraws);
                    for (var view : List.of(colorView, accumulatedView)) {
                        device.currentBatch().executeWorldPipeline(stream, RenderPassDescriptor.builder(() -> "ordered shadows")
                            .withColorAttachment(view, Optional.of(zero)).withDepthAttachment(depthView, OptionalDouble.of(0)).build());
                        encoder.copyTextureToBuffer(view.texture(), readback, (view == colorView ? 5 : 6) * READBACK_STRIDE, () -> {}, 0);
                    }
                    var filters = List.of(new FilteringSettings(5, 9, 1, List.of(domain), List.of()),
                                          new FilteringSettings(5, 9, -1, List.of(), List.of(domain)),
                                          new FilteringSettings(5, 6, 2, List.of(), List.of()));
                    for (int i = 0; i < filters.size(); ++i) {
                        device.currentBatch().executeWorldPipeline(stream, RenderPassDescriptor.builder(() -> "world selection")
                            .withColorAttachment(colorView, Optional.of(zero)).withDepthAttachment(depthView, OptionalDouble.of(0)).build(), filters.get(i));
                        encoder.copyTextureToBuffer(color, readback, (7 + i) * READBACK_STRIDE, () -> {}, 0);
                    }
                    var target = RenderPassDescriptor.builder(() -> "registered world renderer")
                        .withColorAttachment(colorView, Optional.of(zero)).withDepthAttachment(depthView, OptionalDouble.of(0)).build();
                    renderer.registerWorldRenderer("fixture:features", List.of(
                        new WorldDrawPass(20, "raynium:vanilla_forward", FilteringSettings.ALL, true, List.of()),
                        new WorldDrawPass(10, "raynium:vanilla_forward", new FilteringSettings(0, -1, -1, List.of(overlay), List.of()), false, List.of(overlay))));
                    device.setActiveWorldRenderer("fixture:features");
                    device.currentBatch().executeWorldPipeline(device.collectWorldDraws(area, orderedDraws), target);
                    encoder.copyTextureToBuffer(color, readback, 10 * READBACK_STRIDE, () -> {}, 0);
                    renderer.registerWorldRenderer("fixture:urp", List.of(
                        new WorldDrawPass(0, "raynium:urp_forward", FilteringSettings.ALL, true, List.of())));
                    device.setActiveWorldRenderer("fixture:urp");
                    device.currentBatch().executeWorldPipeline(device.collectWorldDraws(area, orderedDraws), target);
                    encoder.copyTextureToBuffer(color, readback, 11 * READBACK_STRIDE, () -> {}, 0);
                }
            }
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }

            float alpha = 128f / 255f;
            float[] forward = {64f / 255f * alpha, 128f / 255f * alpha, 192f / 255f * alpha, alpha};
            float absorption = (float)-Math.log(1 - alpha);
            // At normalized depth 1/2, wavelet depth is 7/16 and the tree visits nodes 5, 2, 1.
            float[] firstCoeffs = {(float)Math.log(2) + 9f / 16 * absorption, 7f / 16 * absorption, (float)Math.sqrt(2) / 16 * absorption, 0};
            float[] lastCoeffs = {0, absorption / 8, 0, 0};
            // Removing this fragment's own contribution leaves the background optical depth log(2).
            float[] accum = {forward[0] / 2, forward[1] / 2, forward[2] / 2, alpha / 2};
            try (var mapped = readback.slice().map(true, false)) {
                var pixels = mapped.data().order(ByteOrder.nativeOrder());
                checkPixels(pixels, 0, GpuFormat.RGBA8_UNORM, forward, 1f / 255);
                checkPixels(pixels, 1, GpuFormat.RGBA32_FLOAT, new float[] {-0.1875f, 0.1875f, 0.5f, 0}, 1e-6f);
                checkPixels(pixels, 2, GpuFormat.RGBA16_FLOAT, firstCoeffs, 0.001f);
                checkPixels(pixels, 3, GpuFormat.RGBA16_FLOAT, lastCoeffs, 0.0001f);
                checkPixels(pixels, 4, GpuFormat.RGBA16_FLOAT, accum, 0.0005f);
                if (!particle) {
                    float middle = alpha * (1 - alpha), first = middle * (1 - alpha);
                    float[] ordered = {first + middle * 64 / 255, middle * 128 / 255, alpha + middle * 192 / 255, alpha + middle + first};
                    checkPixels(pixels, 5, GpuFormat.RGBA8_UNORM, ordered, 2f / 255);
                    checkPixels(pixels, 6, GpuFormat.RGBA16_FLOAT, ordered, 0.001f);
                    checkPixels(pixels, 7, GpuFormat.RGBA8_UNORM, new float[]{middle, 0, alpha, alpha + middle}, 2f / 255);
                    checkPixels(pixels, 8, GpuFormat.RGBA8_UNORM, forward, 1f / 255);
                    checkPixels(pixels, 9, GpuFormat.RGBA8_UNORM, new float[4], 0);
                    float[] claimedFirst = {middle + first * 64 / 255, first * 128 / 255, alpha + first * 192 / 255, alpha + middle + first};
                    checkPixels(pixels, 10, GpuFormat.RGBA8_UNORM, claimedFirst, 2f / 255);
                    checkPixels(pixels, 11, GpuFormat.RGBA8_UNORM, new float[4], 0);
                }
            }
            assertTrue(logs.stream().noneMatch(line -> line.contains("VALIDATION") || line.contains("ERROR")), logs.toString());
        }
    }
}
