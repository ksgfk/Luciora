package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.vertex.DefaultVertexFormat;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.pipeline.IndexType;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.UniformType;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.client.pipeline.WorldAttachment;
import dev.luciora.client.pipeline.WorldFrameGraph;
import dev.luciora.client.pipeline.WorldOitCollector;
import dev.luciora.client.pipeline.WorldRenderQueue;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.OptionalDouble;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.oit.OitStage;
import net.minecraft.client.renderer.pipeline.RenderPipelines;
import net.minecraft.resources.Identifier;
import org.joml.Matrix4f;
import org.joml.Vector4f;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;

@Tag("native")
class NativeWorldOitTest {
    @TempDir
    Path directory;
    private static final int STRIDE = 512;
    private static final int USAGE = GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_TEXTURE_BINDING |
                                     GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_COPY_DST;
    private static final String VERTEX = """
        #version 450
        layout(location=0) in vec3 Position;
        void main(){gl_Position=vec4(Position,1);}
        """;
    private static final String FRAGMENT = """
        #version 450
        uniform sampler2D Sampler2;
        layout(location=0) out vec4 color;
        #if defined(OIT_DEPTH_BOUNDS)
        void main(){color=vec4(0.125,0.25,0.375,1);}
        #elif defined(OIT_TRANSMITTANCE)
        layout(input_attachment_index=0) uniform subpassInput DepthBoundsSampler;
        layout(location=1) out vec4 second;
        void main(){color=subpassLoad(DepthBoundsSampler);second=vec4(0.5,0,0,0);}
        #else
        layout(input_attachment_index=0) uniform subpassInput DepthBoundsSampler;
        layout(input_attachment_index=2) uniform subpassInput Bins0;
        layout(input_attachment_index=3) uniform subpassInput Bins1;
        layout(std140) uniform Extra { vec4 Tint; };
        void main(){ivec2 p=ivec2(gl_FragCoord.xy);
          color=vec4(texelFetch(Sampler2,ivec2(0),0).r,subpassLoad(Bins0).r,subpassLoad(Bins1).r,subpassLoad(DepthBoundsSampler).r)+Tint;}
        #endif
        """;

    private static RenderPipeline geometry(Identifier shader, OitStage stage) {
        var uniforms = BindGroupLayout.builder().withUniform("Sampler2", UniformType.COMBINED_IMAGE_SAMPLER)
            .withUniform("Extra", UniformType.UNIFORM_BUFFER);
        if (stage != OitStage.DEPTH_BOUNDS)
            uniforms.withUniform("DepthBoundsSampler", UniformType.INPUT_ATTACHMENT);
        if (stage == OitStage.ACCUMULATE)
            uniforms.withUniform("Bins0", UniformType.INPUT_ATTACHMENT).withUniform("Bins1", UniformType.INPUT_ATTACHMENT);
        var builder = RenderPipeline.builder().withLocation(shader).withVertexShader(shader).withFragmentShader(shader)
            .withShaderDefine("OIT_" + stage.name()).withBindGroupLayout(uniforms.build()).withCull(false)
            .withPrimitiveTopology(PrimitiveTopology.TRIANGLES).withColorTargetState(ColorTargetState.DEFAULT)
            .withVertexBinding(0, DefaultVertexFormat.POSITION);
        if (stage == OitStage.TRANSMITTANCE)
            builder.withColorTargetState(1, ColorTargetState.DEFAULT);
        return builder.build();
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void stageSpecificModDrawsAndBindingsMatchImmediatePasses(NativeEnvironment.Backend api) throws Exception {
        var id = Identifier.parse("fixture:oit");
        int usage = GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_TEXTURE_BINDING | GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_COPY_DST;
        var geometry = ByteBuffer.allocateDirect(36).order(ByteOrder.nativeOrder());
        geometry.asFloatBuffer().put(new float[] {-1, -1, 0.5f, 3, -1, 0.5f, -1, 3, 0.5f});
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var sources = new NativeRenderPearlTest.Sources(Map.of(Identifier.parse("fixture:shaders/oit.vsh"), VERTEX, Identifier.parse("fixture:shaders/oit.fsh"), FRAGMENT));
             var helpers = new NativeRenderPearlTest.Sources(Map.of(
                 Identifier.parse("minecraft:shaders/core/blit_depth_bounds.fsh"), "#version 450\nlayout(location=0) out vec4 color; void main(){color=vec4(.75,0,0,0);}",
                 Identifier.parse("minecraft:shaders/core/oit_depth_bounds_cull.fsh"), "#version 450\nlayout(location=0) out vec4 color; void main(){ discard; }",
                 Identifier.parse("minecraft:shaders/core/oit_composite.fsh"), "#version 450\nlayout(location=0) out vec4 color; void main(){ discard; }"));
             var copyBounds = TestPipelines.compile(device, RenderPipelines.BLIT_DEPTH_BOUNDS, helpers, Runnable::run).join().finishCompile();
             var cull = TestPipelines.compile(device, RenderPipelines.OIT_DEPTH_BOUNDS_CULL, helpers, Runnable::run).join().finishCompile();
             var composite = TestPipelines.compile(device, RenderPipelines.OIT_COMPOSITE, helpers, Runnable::run).join().finishCompile();
             var boundsProgram = TestPipelines.compile(device, geometry(id, OitStage.DEPTH_BOUNDS), sources, Runnable::run).join().finishCompile();
             var coeffProgram = TestPipelines.compile(device, geometry(id, OitStage.TRANSMITTANCE), sources, Runnable::run).join().finishCompile();
             var accumProgram = TestPipelines.compile(device, geometry(id, OitStage.ACCUMULATE), sources, Runnable::run).join().finishCompile();
             var main = device.createTexture("main", usage, GpuFormat.RGBA8_UNORM, 3, 1, 1, 1); var mainView = device.createTextureView(main);
             var sample = device.createTexture("material", usage, GpuFormat.RGBA32_FLOAT, 1, 1, 1, 1); var sampledView = device.createTextureView(sample);
             var depth = device.createTexture("depth", usage, GpuFormat.D32_FLOAT, 3, 1, 1, 1); var depthView = device.createTextureView(depth);
             var bounds = device.createTexture("bounds", usage, GpuFormat.RGBA32_FLOAT, 3, 1, 1, 1); var boundsView = device.createTextureView(bounds);
             var culled = device.createTexture("culled", usage, GpuFormat.RGBA32_FLOAT, 3, 1, 1, 1); var culledView = device.createTextureView(culled);
             var a = device.createTexture("coeff0", usage, GpuFormat.RGBA16_FLOAT, 3, 1, 1, 1); var av = device.createTextureView(a);
             var b = device.createTexture("coeff1", usage, GpuFormat.RGBA16_FLOAT, 3, 1, 1, 1); var bv = device.createTextureView(b);
             var accum = device.createTexture("accum", usage, GpuFormat.RGBA16_FLOAT, 3, 1, 1, 1); var accumView = device.createTextureView(accum);
             var vb = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, geometry);
             var extra = NativeWorldFeaturesTest.makeUbo(device, 16, uniform -> uniform.putVec4(0.125f, 0, 0, 0));
             var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty());
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 8 * STRIDE)) {
            var programs = List.of(boundsProgram, coeffProgram, accumProgram);
            var encoder = device.createCommandEncoder();
            var target = new TestRenderTarget(() -> "main").withColorAttachment(mainView).withDepthAttachment(depthView).build();
            for (int lane = 0; lane < 2; ++lane) {
                boolean collect = lane != 0;
                for (var value : List.of(bounds, a, b, accum))
                    encoder.clearColorTexture(value, new Vector4f(0));
                encoder.clearColorTexture(culled, new Vector4f(0.75f, 0, 0, 0));
                encoder.clearColorTexture(sample, new Vector4f(0.25f, 0, 0, 1));
                Runnable stages = () -> WorldOitCollector.record(device, target, boundsView, culledView, av, bv, accumView,
                    copyBounds, cull, composite, ignored -> {}, (stage, pass) -> {
                        if (collect)
                            WorldRenderQueue.TRANSLUCENT_BEFORE_TERRAIN.mark(pass, stage);
                        pass.setPipeline(programs.get(stage.ordinal()));
                        pass.setVertexBuffer(0, vb.slice());
                        pass.enableScissor(0, 0, 3 - stage.ordinal(), 1);
                        if (stage == OitStage.ACCUMULATE) {
                            pass.setUniform("Sampler2", sampledView, sampler);
                            pass.setUniform("Extra", extra);
                        }
                        pass.draw(3, 1, 0, 0);
                        pass.disableScissor();
                    });
                if (collect)
                    device.recordWorldNode(target, Map.of(WorldAttachment.DEPTH_BOUNDS, bounds, WorldAttachment.CULLED_BOUNDS, culled, WorldAttachment.TRANSMITTANCE_0, a, WorldAttachment.TRANSMITTANCE_1, b, WorldAttachment.ACCUMULATION, accum), null, WorldFrameGraph.MAIN, stages);
                else
                    stages.run();
                var images = List.of(bounds, a, b, accum);
                for (int i = 0; i < 4; ++i)
                    encoder.copyTextureToBuffer(images.get(i), read, (lane * 4 + i) * STRIDE, 0);
            }
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            float[][] expected = {{0.125f, 0.25f, 0.375f, 1}, {0.75f, 0, 0, 0}, {0.5f, 0, 0, 0}, {0.375f, 0.75f, 0.5f, 0.75f}};
            try (var mapped = read.slice().map(true, false)) {
                var bytes = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                for (int lane = 0; lane < 2; ++lane)
                    for (int i = 0; i < 4; ++i)
                        for (int x = 0; x < 3; ++x)
                            for (int c = 0; c < 4; ++c) {
                                int step = i == 0 ? 4 : 2;
                                int offset = (lane * 4 + i) * STRIDE + (4 * x + c) * step;
                                float value = i == 0 ? bytes.getFloat(offset) : Float.float16ToFloat(bytes.getShort(offset));
                                assertEquals(x < (i == 0 ? 3 : i == 3 ? 1
                                                                      : 2)
                                                 ? expected[i][c]
                                                 : 0,
                                             value,
                                             "lane " + lane + " target " + i + " pixel " + x + " channel " + c);
                            }
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void boatMaskClipsWaterThroughAllOitStages(NativeEnvironment.Backend api) throws Exception {
        var vertices = ByteBuffer.allocateDirect(48).order(ByteOrder.nativeOrder());
        vertices.asFloatBuffer().put(new float[] {-1, -1, .5f, 1, -1, .5f, 1, 1, .5f, -1, 1, .5f});
        var indices = ByteBuffer.allocateDirect(24).order(ByteOrder.nativeOrder());
        indices.asShortBuffer().put(new short[] {0, 1, 2, 2, 3, 0, 2, 1, 0, 0, 3, 2});
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var sources = new VanillaTestShaders();
             var program = TestPipelines.compile(device, RenderPipelines.WATER_MASK, sources, Runnable::run).join().finishCompile();
             var mask = device.createTexture("boat mask", USAGE, GpuFormat.R32_FLOAT, 2, 1, 1, 1); var mv = device.createTextureView(mask);
             var color = device.createTexture("world", USAGE, GpuFormat.RGBA8_UNORM, 2, 1, 1, 1); var cv = device.createTextureView(color);
             var depth = device.createTexture("depth", USAGE, GpuFormat.D32_FLOAT, 2, 1, 1, 1); var dv = device.createTextureView(depth);
             var projection = NativeWorldFeaturesTest.makeUbo(device, 64, b -> b.putMat4f(new Matrix4f()));
             var transforms = NativeWorldFeaturesTest.makeUbo(device, 192, b -> b.putMat4f(new Matrix4f()));
             var vb = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, vertices); var ib = device.createBuffer(null, GpuBuffer.USAGE_INDEX, indices);
             var raw = device.createTexture("bounds", USAGE, GpuFormat.RGBA32_FLOAT, 2, 1, 1, 1); var rv = device.createTextureView(raw);
             var culled = device.createTexture("culled", USAGE, GpuFormat.RGBA32_FLOAT, 2, 1, 1, 1); var fv = device.createTextureView(culled);
             var bins0 = device.createTexture("bins0", USAGE, GpuFormat.RGBA16_FLOAT, 2, 1, 1, 1); var b0 = device.createTextureView(bins0);
             var bins1 = device.createTexture("bins1", USAGE, GpuFormat.RGBA16_FLOAT, 2, 1, 1, 1); var b1 = device.createTextureView(bins1);
             var accum = device.createTexture("accumulation", USAGE, GpuFormat.RGBA16_FLOAT, 2, 1, 1, 1); var av = device.createTextureView(accum);
             var atlas = device.createTexture("water tint", USAGE, GpuFormat.RGBA8_UNORM, 1, 1, 1, 1); var at = device.createTextureView(atlas);
             var light = device.createTexture("light", USAGE, GpuFormat.RGBA8_UNORM, 1, 1, 1, 1); var lv = device.createTextureView(light);
             var nearest = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty());
             var terrain = NativeWorldFeaturesTest.makeUbo(device, 80, b -> b.putMat4f(new Matrix4f()).putInt(1).putInt(1));
             var section = NativeWorldFeaturesTest.makeUbo(device, 32, b -> b.putInt(0).putInt(0).putInt(0).putFloat(1).putInt(0).putInt(2));
             var fog = NativeWorldFeaturesTest.makeUbo(device, 48, b -> b.putVec4(0,0,0,1).putVec4(100,200,100,200).putVec2(200,200));
             var globals = NativeWorldFeaturesTest.makeUbo(device, 48, b -> b.putVec4(0,0,0,0).putVec4(0,0,0,0).putVec4(2,1,0,0));
             var waterProjection = NativeWorldFeaturesTest.makeUbo(device, 64, b -> b.putMat4f(new Matrix4f().translation(0,0,0.25f)));
             var packed = device.createBuffer(null, GpuBuffer.USAGE_UNIFORM_TEXEL_BUFFER, waterQuad(vertices));
             var copy = TestPipelines.compile(device, RenderPipelines.BLIT_DEPTH_BOUNDS, sources, Runnable::run).join().finishCompile();
             var cull = TestPipelines.compile(device, RenderPipelines.OIT_DEPTH_BOUNDS_CULL, sources, Runnable::run).join().finishCompile();
             var composite = TestPipelines.compile(device, RenderPipelines.OIT_COMPOSITE, sources, Runnable::run).join().finishCompile();
             var waterBounds = TestPipelines.compile(device, ChunkSectionLayer.TRANSLUCENT.pipeline(false,false,false,false,OitStage.DEPTH_BOUNDS,true), sources, Runnable::run).join().finishCompile();
             var waterBins = TestPipelines.compile(device, ChunkSectionLayer.TRANSLUCENT.pipeline(false,false,false,false,OitStage.TRANSMITTANCE,true), sources, Runnable::run).join().finishCompile();
             var waterColor = TestPipelines.compile(device, ChunkSectionLayer.TRANSLUCENT.pipeline(false,false,false,false,OitStage.ACCUMULATE,true), sources, Runnable::run).join().finishCompile();
             var read = device.createBuffer(null, GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 5 * STRIDE)) {
            var main = new TestRenderTarget(() -> "world").withColorAttachment(cv).withDepthAttachment(dv).build();
            var target = new TestRenderTarget(() -> "water mask").withColorAttachment(mv).build();
            var encoder = device.createCommandEncoder();
            encoder.clearColorTexture(color, new Vector4f(0,0,0,1));
            encoder.clearDepthTexture(depth, 0);
            encoder.clearColorTexture(raw, new Vector4f(-Float.MAX_VALUE,0,0,0));
            for (var texture : List.of(culled, bins0, bins1, accum))
                encoder.clearColorTexture(texture, new Vector4f(0));
            encoder.clearColorTexture(atlas, new Vector4f(1,0,0,.5f));
            encoder.clearColorTexture(light, new Vector4f(1));
            var water = List.of(waterBounds, waterBins, waterColor);
            device.recordWorldNode(main, Map.of(WorldAttachment.WATER_MASK, mask, WorldAttachment.DEPTH_BOUNDS, raw,
                WorldAttachment.CULLED_BOUNDS, culled, WorldAttachment.TRANSMITTANCE_0, bins0,
                WorldAttachment.TRANSMITTANCE_1, bins1, WorldAttachment.ACCUMULATION, accum), null, WorldFrameGraph.MAIN, () -> {
                try (var pass = device.openWorldStage(target)) {
                    WorldRenderQueue.WATER_MASK.mark(pass);
                    pass.setPipeline(program);
                    pass.setUniform("Projection", projection);
                    pass.setUniform("DynamicTransforms", transforms);
                    pass.setVertexBuffer(0, vb.slice());
                    pass.setIndexBuffer(ib, IndexType.SHORT);
                    pass.enableScissor(0, 0, 1, 1);
                    pass.drawIndexed(12, 1, 0, 0, 0);
                }
                WorldOitCollector.record(device, main, rv, fv, b0, b1, av, copy, cull, composite,
                    pass -> pass.setUniform("Projection", waterProjection), (stage, pass) -> {
                        WorldRenderQueue.TRANSLUCENT_BEFORE_TERRAIN.mark(pass, stage);
                        pass.setPipeline(water.get(stage.ordinal()));
                        pass.setUniform("TerrainUniform", terrain);
                        pass.setUniform("ChunkSection", section);
                        pass.setUniform("TerrainVertexBuffer", packed);
                        pass.setUniform("Globals", globals);
                        pass.setUniform("Fog", fog);
                        pass.setUniform("WaterMaskSampler", mv, nearest);
                        pass.setUniform("Sampler0", at, nearest);
                        pass.setUniform("Sampler2", lv, nearest);
                        pass.setIndexBuffer(ib, IndexType.SHORT);
                        pass.drawIndexed(12, 1, 0, 0, 0);
                    });
            });
            encoder.copyTextureToBuffer(color, read, STRIDE, 0);
            encoder.copyTextureToBuffer(mask, read, 0, 0);
            encoder.copyTextureToBuffer(raw, read, 2 * STRIDE, 0);
            encoder.copyTextureToBuffer(bins1, read, 3 * STRIDE, 0);
            encoder.copyTextureToBuffer(accum, read, 4 * STRIDE, 0);
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            try (var mapped = read.slice().map(true, false)) {
                var pixels = mapped.data().order(ByteOrder.nativeOrder());
                assertEquals(.5f, pixels.getFloat(0));
                assertEquals(-1f, pixels.getFloat(4));
                assertEquals(0, pixels.getInt(STRIDE) & 0xffffff, "water under boat");
                assertEquals(0, pixels.getFloat(2 * STRIDE + 8), "masked depth bounds");
                assertEquals(.5f, pixels.getFloat(2 * STRIDE + 24), "water depth bounds");
                assertEquals(0, pixels.getShort(3 * STRIDE + 6), "masked absorbance");
                assertTrue(Float.float16ToFloat(pixels.getShort(3 * STRIDE + 14)) > 0, "water absorbance");
                assertEquals(0, pixels.getShort(4 * STRIDE), "masked accumulation");
                assertTrue(Float.float16ToFloat(pixels.getShort(4 * STRIDE + 8)) > 0, "water red accumulation");
                assertEquals(128, pixels.get(STRIDE + 4) & 255, 2, "composited water");
                assertEquals(0, pixels.getInt(STRIDE + 4) & 0xffff00);
            }
        }
    }

    private static ByteBuffer waterQuad(ByteBuffer positions) {
        var face = ByteBuffer.allocateDirect(160).order(ByteOrder.nativeOrder());
        face.putInt(0, 0x070707).putInt(4, -1).putInt(8, -1);
        for (int i = 0; i < 4; ++i) {
            int at = 32 + i * 32;
            face.putFloat(at, positions.getFloat(i * 12)).putFloat(at + 4, positions.getFloat(i * 12 + 4)).putFloat(at + 8, 0.25f);
            face.putFloat(at + 12, i % 2).putFloat(at + 16, i / 2);
        }
        return face;
    }
}
