package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.junit.jupiter.api.Assertions.fail;

import com.google.gson.JsonParser;
import com.mojang.blaze3d.buffers.Std140SizeCalculator;
import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.pipeline.UniformType;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.serialization.JsonOps;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Objects;
import java.util.Optional;
import java.util.OptionalDouble;
import net.minecraft.client.renderer.PostChainConfig;
import net.minecraft.client.renderer.RenderPassLayouts;
import net.minecraft.client.renderer.pipeline.RenderPipelines;
import net.minecraft.resources.Identifier;
import org.joml.Vector4f;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;
import org.slf4j.LoggerFactory;

@Tag("native")
class NativePostEffectsTest {
    @TempDir
    Path directory;

    static List<PostChainConfig.Pass> vanillaStages() throws Exception {
        var stages = new ArrayList<PostChainConfig.Pass>();
        for (String chain : List.of("blur", "creeper", "entity_outline", "invert", "spider")) {
            try (var reader = new InputStreamReader(Objects.requireNonNull(NativePostEffectsTest.class.getResourceAsStream("/assets/minecraft/post_effect/" + chain + ".json")),
                                                    StandardCharsets.UTF_8)) {
                stages.addAll(PostChainConfig.CODEC.parse(JsonOps.INSTANCE, JsonParser.parseReader(reader)).getOrThrow().passes());
            }
        }
        return List.copyOf(stages);
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void comparesPackagedStagesWithVanillaGlsl(NativeEnvironment.Backend api) throws Exception {
        var stages = vanillaStages();
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), LoggerFactory.getLogger("post-test"));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory); var vanilla = new NativeRenderPearlTest.Sources()) {
            var changed = new HashMap<Identifier, String>();
            for (var stage : stages) {
                var id = stage.fragmentShaderId();
                changed.put(id.withPrefix("shaders/").withSuffix(ShaderType.FRAGMENT.getExtension()), vanilla.getShader(id, ShaderType.FRAGMENT) + "\n// compile the GLSL reference\n");
            }
            assertEquals(8, changed.size());
            try (var external = new NativeRenderPearlTest.Sources(changed)) {
                for (var stage : stages)
                    compareStage(device, renderer, stage, vanilla, external);
            }
            device.replaceShaderPacks(List.of());
            for (var stage : stages)
                assertNull(TestPipelines.compile(device, pipeline(stage), vanilla, Runnable::run).join().finishCompile(), stage.fragmentShaderId().toString());
        }
    }

    static RenderPipeline pipeline(PostChainConfig.Pass stage) {
        var layout = BindGroupLayout.builder().withUniform("SamplerInfo", UniformType.UNIFORM_BUFFER);
        for (var input : stage.inputs())
            layout.withUniform(input.samplerName() + "Sampler", UniformType.COMBINED_IMAGE_SAMPLER);
        for (String name : stage.uniforms().keySet())
            layout.withUniform(name, UniformType.UNIFORM_BUFFER);
        return RenderPipeline.builder(RenderPipelines.GLOBALS_SNIPPET).withPrimitiveTopology(PrimitiveTopology.TRIANGLES).withLocation(stage.fragmentShaderId()).withVertexShader(stage.vertexShaderId()).withFragmentShader(stage.fragmentShaderId()).withBindGroupLayout(layout.build()).withColorTargetState(ColorTargetState.DEFAULT).build();
    }

    private static void compareStage(LucioraGpuDevice device, NativeRenderer renderer, PostChainConfig.Pass stage,
                                     NativeRenderPearlTest.Sources vanilla, NativeRenderPearlTest.Sources external) {
        final int width = 8, height = 6, bytes = width * height * 4;
        var pipeline = pipeline(stage);
        var uniforms = new HashMap<String, GpuBuffer>();
        try (var baked = TestPipelines.compile(device, pipeline, vanilla, Runnable::run).join().finishCompile();
             var reference = TestPipelines.compile(device, pipeline, external, Runnable::run).join().finishCompile();
             var main = renderer.createTexture(width, height, 1, NativeTexture.Format.RGBA8); var mainView = device.createTextureView(main);
             var blur = renderer.createTexture(width, height, 1, NativeTexture.Format.RGBA8); var blurView = device.createTextureView(blur);
             var nearest = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty());
             var linear = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.LINEAR, FilterMode.LINEAR, 1, OptionalDouble.empty());
             var target = device.createTexture("post", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, width, height, 1, 1);
             var view = device.createTextureView(target); var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 2 * bytes)) {
            assertNotNull(baked, stage.fragmentShaderId().toString());
            assertNotNull(reference, stage.fragmentShaderId().toString());
            var pixels = new byte[bytes];
            for (int i = 0; i < bytes; ++i)
                pixels[i] = (byte)(13 * i + 5 * (i / (4 * width)));
            main.upload(0, 0, 0, width, height, pixels);
            for (int i = 0; i < bytes; ++i)
                pixels[i] = (byte)~pixels[i];
            blur.upload(0, 0, 0, width, height, pixels);
            uniforms.put("SamplerInfo", NativeWorldFeaturesTest.makeUbo(device, 8 * (1 + stage.inputs().size()), b -> {
                b.putVec2(width, height);
                for (var input : stage.inputs())
                    b.putVec2(width, height);
            }));
            uniforms.put("Globals", NativeWorldFeaturesTest.makeUbo(device, 48, b -> b.putVec4(0, 0, 0, 0).putVec4(0, 0, 0, 0).putVec2(width, height).putInt(2).putInt(0)));
            stage.uniforms().forEach((name, values) -> {
                var size = new Std140SizeCalculator();
                values.forEach(v -> v.addSize(size));
                uniforms.put(name, NativeWorldFeaturesTest.makeUbo(device, size.get(), b -> values.forEach(v -> v.writeTo(b))));
            });
            var encoder = device.createCommandEncoder();
            for (int lane = 0; lane < 2; ++lane) {
                try (var pass = encoder.createRenderPass(stage.fragmentShaderId()::toString, RenderPassLayouts.COLOR_ONLY, view, Optional.of(new Vector4f(lane, 0, 1 - lane, 1)))) {
                    pass.setPipeline(lane == 0 ? baked : reference);
                    uniforms.forEach(pass::setUniform);
                    for (var input : stage.inputs()) {
                        boolean bilinear = input instanceof PostChainConfig.TargetInput t ? t.bilinear() : ((PostChainConfig.TextureInput)input).bilinear();
                        pass.setUniform(input.samplerName() + "Sampler", input.samplerName().equals("Blur") ? blurView : mainView, bilinear ? linear : nearest);
                    }
                    pass.draw(3, 1, 0, 0);
                }
                encoder.copyTextureToBuffer(target, read, lane * bytes, 0);
            }
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            try (var mapped = read.slice().map(true, false)) {
                var data = mapped.data();
                for (int i = 0; i < bytes; ++i) {
                    int actual = Byte.toUnsignedInt(data.get(i)), expected = Byte.toUnsignedInt(data.get(bytes + i));
                    if (Math.abs(actual - expected) > 2)
                        fail(stage.fragmentShaderId() + " byte " + i + " expected " + expected + ", got " + actual);
                }
            }
        } finally {
            uniforms.values().forEach(GpuBuffer::close);
        }
    }
}
