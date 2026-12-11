package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.blaze3d.vertex.VertexFormat;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.BlendFunction;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.pipeline.IndexType;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.pipeline.UniformType;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Optional;
import java.util.OptionalDouble;
import net.minecraft.client.renderer.RenderPassLayouts;
import net.minecraft.resources.Identifier;
import org.joml.Vector4f;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;

@Tag("native")
class NativeModShaderCompatTest {
    @TempDir
    Path directory;
    private record Sources(String vertex, String fragment) implements ShaderSource {
        public String getShader(Identifier id, ShaderType stage) {
            return stage == ShaderType.VERTEX ? vertex : fragment;
        }
        public CachedIncludeSource getInclude(Identifier id) {
            return null;
        }
        public void close() {}
    }
    private static ByteBuffer bytes(int size) {
        return ByteBuffer.allocateDirect(size).order(ByteOrder.nativeOrder());
    }
    private static int[] read(LucioraGpuDevice device, CommandEncoder encoder, GpuTexture image) {
        int count = image.getWidth(0) * image.getHeight(0);
        try (var buffer = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, count * 4)) {
            encoder.copyTextureToBuffer(image, buffer, 0, 0);
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            try (var mapping = buffer.slice().map(true, false)) {
                int[] pixels = new int[count];
                mapping.data().order(ByteOrder.LITTLE_ENDIAN).asIntBuffer().get(pixels);
                return pixels;
            }
        }
    }
    private static final Sources POINTS = new Sources("""
        #version 450
        layout(location=0) in float centerX;
        layout(location=1) in float centerY;
        layout(location=0) flat out ivec2 ids;
        void main(){
            gl_Position=vec4(centerX,centerY,0,1);
            ids=ivec2(gl_VertexIndex,gl_InstanceIndex);
            gl_PointSize=float(2+gl_InstanceIndex*2);
        }
        """, """
        #version 450
        layout(location=0) flat in ivec2 ids;
        layout(location=0) out vec4 color;
        void main(){
            vec2 delta=gl_PointCoord-0.5;
            if(dot(delta,delta)>0.25) discard;
            color=vec4(float(ids.x+1)/255,float(ids.y)/255,gl_PointCoord.y<0.5?1:0,1);
        }
        """);
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void pointSpritesRespectIndicesSlotsInstancesAndTargetExtent(NativeEnvironment.Backend backend) throws Exception {
        var def = NativeRenderPearlTest.pushPipeline()
                      .withPrimitiveTopology(PrimitiveTopology.POINTS)
                      .withVertexBinding(0, VertexFormat.builder(0).addAttribute("centerX", GpuFormat.R32_FLOAT).build())
                      .withVertexBinding(1, VertexFormat.builder(1).addAttribute("centerY", GpuFormat.R32_FLOAT).build())
                      .build();
        var data = bytes(36).putInt(0);
        for (int i = 0; i < 8; i++)
            data.putFloat((i - 3.5f) / 4);
        try (var env =
                 new NativeEnvironment(NativeTestSupport.locate(directory), backend, true, NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime();
             var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var compiled = TestPipelines.compile(device, def, POINTS, Runnable::run).join().finishCompile();
             var xs = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, data.flip());
             var ys = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, bytes(16).putInt(0).putFloat(0).putFloat(-0.5f).putFloat(0.5f).flip())) {
            assertNotNull(compiled);
            for (int width : new int[] {64, 32})
                for (int stride : new int[] {0, 2, 4}) {
                    int height = width / 2;
                    var indices = bytes(4 * Math.max(stride, 2));
                    for (int index : new int[] {0, 6, 3, 8}) {
                        if (stride == 4)
                            indices.putInt(index);
                        else
                            indices.putShort((short)index);
                    }
                    try (var image = device.createTexture("point target", GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_RENDER_ATTACHMENT,
                                                          GpuFormat.RGBA8_UNORM, width, height, 1, 1);
                         var view = device.createTextureView(image); var ib = device.createBuffer(null, GpuBuffer.USAGE_INDEX, indices.flip())) {
                        var encoder = device.createCommandEncoder();
                        try (var pass = encoder.createRenderPass(() -> "mod points", RenderPassLayouts.COLOR_ONLY, view, Optional.of(new Vector4f(0, 0, 0, 1)))) {
                            pass.setPipeline(compiled);
                            pass.setVertexBuffer(0, xs.slice(4, 32));
                            pass.setVertexBuffer(1, ys.slice(4, 12));
                            if (stride == 0)
                                pass.draw(2, 2, 1, 1);
                            else {
                                pass.setIndexBuffer(ib, stride == 2 ? IndexType.SHORT : IndexType.INT);
                                pass.drawIndexed(3, 2, 1, -1, 1);
                            }
                        }
                        var got = read(device, encoder, image);
                        int[] expected = new int[width * height];
                        Arrays.fill(expected, 0xff000000);
                        for (int inst = 1; inst <= 2; inst++)
                            for (int vertex : stride == 0 ? new int[] {1, 2} : new int[] {5, 2, 7}) {
                                float cx = (vertex + 0.5f) * width / 8, cy = height * (inst == 1 ? 0.25f : 0.75f), radius = 1 + inst;
                                for (int y = 0; y < height; y++)
                                    for (int x = 0; x < width; x++) {
                                        float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
                                        if (dx * dx + dy * dy <= radius * radius)
                                            expected[y * width + x] = 0xff000000 | (dy < 0 ? 0xff0000 : 0) | (inst << 8) | (vertex + 1);
                                    }
                            }
                        for (int i = 0; i < got.length; i++)
                            assertEquals(expected[i], got[i], backend + " " + width + " stride " + stride + " pixel " + i);
                    }
                }
        }
    }

    private static final String FULLSCREEN = """
        #version 450
        void main(){ vec2 p=vec2((gl_VertexIndex<<1)&2,gl_VertexIndex&2);gl_Position=vec4(p*2-1,0,1);gl_PointSize=2; }
        """;
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void drawsDynamicBoneAndNestedStructArrays(NativeEnvironment.Backend backend) throws Exception {
        var layout = BindGroupLayout.builder().withUniform("Scene", UniformType.UNIFORM_BUFFER).build();
        var def = NativeRenderPearlTest.pushPipeline().withBindGroupLayout(layout).build();
        var source = new Sources(FULLSCREEN, """
            #version 450
            struct Effect { vec4 color; float time; };
            layout(std140,row_major,binding=0) uniform Scene {mat4 bones[16];Effect effects[2];} scene;
            layout(location=0) out vec4 result;
            float choose(float time){return time;}
            void main() {
                int i=int(gl_FragCoord.x);
                Effect effect=scene.effects[i];
                vec4 color=effect.color;
                float time=scene.bones[14+i][1][2];
                result=vec4(color.r,choose(time),effect.time,1);
            }
            """);
        var data = bytes(1280);
        data.putFloat(14 * 64 + 2 * 16 + 4, 1);
        data.putFloat(1024, 1);
        data.putFloat(1024 + 32 + 16, 1);
        try (var env =
                 new NativeEnvironment(NativeTestSupport.locate(directory), backend, true, NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime();
             var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var pipeline = TestPipelines.compile(device, def, source, Runnable::run).join().finishCompile();
             var scene = device.createBuffer(null, GpuBuffer.USAGE_UNIFORM, data);
             var image = device.createTexture("dynamic arrays", GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_RENDER_ATTACHMENT,
                                              GpuFormat.RGBA8_UNORM, 2, 1, 1, 1);
             var target = device.createTextureView(image)) {
            assertNotNull(pipeline);
            var encoder = device.createCommandEncoder();
            try (var pass = encoder.createRenderPass(() -> "bone transforms", RenderPassLayouts.COLOR_ONLY, target, Optional.empty())) {
                pass.setPipeline(pipeline);
                pass.setUniform("Scene", scene);
                pass.draw(3, 1, 0, 0);
            }
            var pixels = read(device, encoder, image);
            assertEquals(0xff00ffff, pixels[0]);
            assertEquals(0xffff0000, pixels[1]);
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void blendsQuadAgainstSampledSceneDepth(NativeEnvironment.Backend backend) throws Exception {
        var layout = BindGroupLayout.builder().withUniform("SceneDepth", UniformType.COMBINED_IMAGE_SAMPLER).build();
        var def = NativeRenderPearlTest.pushPipeline().withPrimitiveTopology(PrimitiveTopology.QUADS).withBindGroupLayout(layout).withColorTargetState(new ColorTargetState(BlendFunction.TRANSLUCENT)).build();
        var sources = new Sources("""
            #version 450
            void writeSize(float size) { if(size > 0) gl_PointSize = size; }
            void main() {
                vec2 p = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1);
                writeSize(p.y); gl_Position = vec4(p*2.0-1.0,0.25,1);
            }
            """, """
            #version 450
            layout(binding=0) uniform sampler2D SceneDepth;
            layout(location=0) out vec4 color;
            void main() {
                float fade=clamp(texelFetch(SceneDepth,ivec2(gl_FragCoord.xy),0).r-gl_FragCoord.z,0,1);
                color=vec4(1,0,0,fade);
            }
            """);
        int flags = GpuTexture.USAGE_RENDER_ATTACHMENT;
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, true, NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime();
             var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var pipeline = TestPipelines.compile(device, def, sources, Runnable::run).join().finishCompile();
             var indices = device.createBuffer(null, GpuBuffer.USAGE_INDEX, bytes(12).putShort((short)0).putShort((short)1).putShort((short)2).putShort((short)2).putShort((short)1).putShort((short)3).flip());
             var depth = device.createTexture("scene depth", flags | GpuTexture.USAGE_TEXTURE_BINDING | GpuTexture.USAGE_COPY_DST, GpuFormat.D32_FLOAT, 4, 4, 1, 1);
             var image = device.createTexture("soft particles", flags | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 4, 4, 1, 1);
             var target = device.createTextureView(image); var depthView = device.createTextureView(depth);
             var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.of(0))) {
            assertNotNull(pipeline);
            var encoder = device.createCommandEncoder();
            encoder.clearDepthTexture(depth, 0.5);
            try (var pass = encoder.createRenderPass(() -> "depth fade", RenderPassLayouts.COLOR_ONLY, target, Optional.of(new Vector4f(0, 0, 1, 1)))) {
                pass.setPipeline(pipeline);
                pass.setUniform("SceneDepth", depthView, sampler);
                pass.setIndexBuffer(indices, IndexType.SHORT);
                pass.drawIndexed(6, 1, 0, 0, 0);
            }
            for (int pixel : read(device, encoder, image)) {
                assertEquals(0x00bf0040, pixel & 0x00ffffff);
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void samplesArrayIntegerAndDepthViews(NativeEnvironment.Backend backend) throws Exception {
        var samplerNames = new String[] {"Layer", "Face", "Signed", "Unsigned", "Depth"};
        var layout = BindGroupLayout.builder();
        for (String name : samplerNames)
            layout.withUniform(name, UniformType.COMBINED_IMAGE_SAMPLER);
        var def = NativeRenderPearlTest.pushPipeline().withBindGroupLayout(layout.build()).build();
        var sources = new Sources(FULLSCREEN, """
            #version 450
            layout(binding=0) uniform sampler2DArray Layer;
            layout(binding=1) uniform samplerCubeArray Face;
            layout(binding=2) uniform isampler2D Signed;
            layout(binding=3) uniform usampler2D Unsigned;
            layout(binding=4) uniform sampler2D Depth;
            layout(location=0) out vec4 color;
            void main() {
                float r=texelFetch(Layer,ivec3(0,0,textureSize(Layer,0).z-1),0).r;
                float g=texture(Face,vec4(1,0,0,float(textureSize(Face,0).z-1))).r;
                int sum=texelFetch(Signed,ivec2(0),0).r+int(texelFetch(Unsigned,ivec2(0),0).r);
                color=vec4(r,g,float(sum)/255,texelFetch(Depth,ivec2(0),0).r);
            }
            """);
        int sample = GpuTexture.USAGE_TEXTURE_BINDING | GpuTexture.USAGE_COPY_DST;
        try (var env =
                 new NativeEnvironment(NativeTestSupport.locate(directory), backend, true, NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime();
             var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var pipeline = TestPipelines.compile(device, def, sources, Runnable::run).join().finishCompile();
             var signed = device.createTexture("signed", sample, GpuFormat.R8_SINT, 1, 1, 1, 1);
             var unsigned = device.createTexture("unsigned", sample, GpuFormat.R8_UINT, 1, 1, 1, 1);
             var depth = device.createTexture("scene depth", sample | GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.D32_FLOAT, 1, 1, 1, 1);
             var sv = device.createTextureView(signed); var uv = device.createTextureView(unsigned); var dv = device.createTextureView(depth);
             var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1,
                                                OptionalDouble.of(0));
             var image = device.createTexture("output", GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.RGBA8_UNORM, 2,
                                              2, 1, 1);
             var target = device.createTextureView(image)) {
            assertNotNull(pipeline);
            for (int layers : new int[] {1, 4}) {
                int faces = layers == 1 ? 6 : 12;
                try (var layer = device.createTexture("array", sample, GpuFormat.R8_UNORM, 1, 1, layers, 1);
                     var cube =
                         device.createTexture("cube array", sample | GpuTexture.USAGE_CUBEMAP_COMPATIBLE, GpuFormat.R8_UNORM, 1, 1, faces, 1);
                     var lv = device.createTextureView(layer); var cv = device.createTextureView(cube)) {
                    var encoder = device.createCommandEncoder();
                    for (int i = 0; i < layers; i++)
                        encoder.writeToTexture(layer, bytes(1).put(0, (byte)(14 + i)), 0, i, 0, 0, 1, 1);
                    for (int i = 0; i < faces; i++)
                        encoder.writeToTexture(cube, bytes(1).put(0, (byte)(61 + i)), 0, i, 0, 0, 1, 1);
                    encoder.writeToTexture(signed, bytes(1).put(0, (byte)-9), 0, 0, 0, 0, 1, 1);
                    encoder.writeToTexture(unsigned, bytes(1).put(0, (byte)201), 0, 0, 0, 0, 1, 1);
                    encoder.clearDepthTexture(depth, 0.25);
                    try (var pass = encoder.createRenderPass(() -> "sample scene", RenderPassLayouts.COLOR_ONLY, target, Optional.empty())) {
                        pass.setPipeline(pipeline);
                        pass.setUniform("Layer", lv, sampler);
                        pass.setUniform("Face", cv, sampler);
                        pass.setUniform("Signed", sv, sampler);
                        pass.setUniform("Unsigned", uv, sampler);
                        pass.setUniform("Depth", dv, sampler);
                        pass.draw(3, 1, 0, 0);
                    }
                    for (int pixel : read(device, encoder, image))
                        assertEquals(Integer.toHexString(0x40c00000 | ((61 + faces - 6) << 8) | (14 + layers - 1)), Integer.toHexString(pixel),
                                     "layers " + layers);
                }
            }
        }
    }
}
