package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.pipeline.UniformType;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Objects;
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
class NativeSubpassTest {
    @TempDir
    Path directory;

    static List<NativeEnvironment.Backend> backends() {
        return NativePlatform.current().supportedBackends();
    }

    private static final ShaderSource COPY = new ShaderSource() {
        @Override
        public String getShader(Identifier id, ShaderType stage) {
            return stage == ShaderType.VERTEX
                ? "#version 450\nvoid main(){vec2 p=vec2((gl_VertexIndex<<1)&2, gl_VertexIndex&2);gl_Position=vec4(p*2-1,0,1);}"
                : "#version 450\n#define PREVIOUS_INDEX 0\nlayout(binding=3, input_attachment_index=PREVIOUS_INDEX, set=1) uniform subpassInput Previous;"
                    + "layout(location=0) out vec4 color;void main(){color=subpassLoad(Previous).grba;}";
        }
        @Override
        public CachedIncludeSource getInclude(Identifier id) {
            return null;
        }
        @Override
        public void close() {}
    };

    @ParameterizedTest
    @MethodSource("backends")
    void readsFirstSubpassIntoSecondTarget(NativeEnvironment.Backend backend) throws Exception {
        var layout = RenderPassLayout.builder("color subpasses");
        var first = layout.withAttachment(GpuFormat.RGBA8_UNORM);
        var second = layout.withAttachment(GpuFormat.RGBA8_UNORM);
        layout.withSubpass("first").withColorAttachment(first);
        layout.withSubpass("second").withColorAttachment(second).withInputAttachment(first);
        layout.withSubpass("preserve").withColorAttachment(first);
        var passLayout = layout.build();
        var id = Identifier.parse("luciora:test_subpass");
        var definition = RenderPipeline.builder().withLocation(id).withVertexShader(id).withFragmentShader(id)
            .withPrimitiveTopology(PrimitiveTopology.TRIANGLES).withCull(false).withColorTargetState(ColorTargetState.DEFAULT)
            .withBindGroupLayout(BindGroupLayout.builder().withUniform("Previous", UniformType.INPUT_ATTACHMENT).build()).build();
        var payload = new NativeLibraryLocator(directory, null).locate().orElseThrow();
        int usage = GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_TEXTURE_BINDING;
        try (var environment = new NativeEnvironment(payload, backend, true, LoggerFactory.getLogger(NativeSubpassTest.class));
             var runtime = environment.createRuntime();
             var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeRenderer.SubmissionMode.AUTO);
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var compiled = Objects.requireNonNull(device.compilePipeline(definition, passLayout.subpass(1), COPY, Runnable::run).join().finishCompile());
             var red = device.createTexture("red", usage, GpuFormat.RGBA8_UNORM, 2, 1, 1, 1);
             var green = device.createTexture("green", usage, GpuFormat.RGBA8_UNORM, 2, 1, 1, 1);
             var redView = device.createTextureView(red);
             var greenView = device.createTextureView(green);
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 520)) {
            assertEquals(renderer.passLayout(passLayout), renderer.passLayout(passLayout));
            var builder = RenderPassDescriptor.builder(passLayout);
            builder.withAttachment(redView, new Vector4f(1, 0, 0, 1));
            builder.withAttachment(greenView, new Vector4f(0, 0, 1, 1));
            var encoder = device.createCommandEncoder();
            try (var pass = encoder.createRenderPass(builder.build())) {
                pass.nextSubpass();
                pass.setPipeline(compiled);
                pass.setUniform("Previous", redView);
                pass.draw(3, 1, 0, 0);
                pass.nextSubpass();
            }
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            // Register the translated pair again after the worker has released the uploaded bytecode.
            var load = RenderPassDescriptor.builder(passLayout);
            load.withAttachment(redView);
            load.withAttachment(greenView, new Vector4f());
            try (var cached = Objects.requireNonNull(device.compilePipeline(definition, passLayout.subpass(1), COPY, Runnable::run).join().finishCompile());
                 var pass = encoder.createRenderPass(load.build())) {
                pass.nextSubpass();
                pass.setPipeline(cached);
                pass.setUniform("Previous", redView);
                pass.draw(3, 1, 0, 0);
                pass.nextSubpass();
            }
            encoder.copyTextureToBuffer(red, read, 0, 0);
            encoder.copyTextureToBuffer(green, read, 512, 0);
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            try (var mapped = read.slice().map(true, false)) {
                for (int pixel = 0; pixel < 2; ++pixel) {
                    assertEquals(0xff0000ff, mapped.data().getInt(pixel * 4));
                    assertEquals(0xff00ff00, mapped.data().getInt(512 + pixel * 4));
                }
            }
        }
    }

    @ParameterizedTest
    @MethodSource("backends")
    void compositesVanillaOitBins(NativeEnvironment.Backend backend) throws Exception {
        var payload = new NativeLibraryLocator(directory, null).locate().orElseThrow();
        var layout = RenderPassLayouts.OIT;
        try (var environment = new NativeEnvironment(payload, backend, true, LoggerFactory.getLogger(NativeSubpassTest.class));
             var runtime = environment.createRuntime();
             var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeRenderer.SubmissionMode.AUTO);
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var sources = new VanillaTestShaders();
             var initial = Objects.requireNonNull(device.compilePipeline(RenderPipelines.OIT_COMPOSITE,
                 RenderPassLayouts.OIT_COMPOSITE_SUBPASS, sources, Runnable::run).join().finishCompile());
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 8)) {
            var images = new ArrayList<GpuTexture>();
            var views = new ArrayList<GpuTextureView>();
            var clear = List.of(new Vector4f(), new Vector4f(), new Vector4f(), new Vector4f(0, 1, 0.5f, 0),
                                new Vector4f(), new Vector4f((float)Math.log(2)), new Vector4f(1, 0, 0, 1));
            // A resource reload creates a distinct Java object for the same native pack.
            device.replaceShaderPacks(List.of(NativeShaderPack.builtinSrp()));
            try (var compiled = Objects.requireNonNull(device.compilePipeline(RenderPipelines.OIT_COMPOSITE,
                     RenderPassLayouts.OIT_COMPOSITE_SUBPASS, sources, Runnable::run).join().finishCompile())) {
                var descriptor = RenderPassDescriptor.builder(layout);
                for (var format : layout.attachmentFormats()) {
                    int index = images.size();
                    var image = device.createTexture("oit" + index, GpuTexture.USAGE_RENDER_ATTACHMENT |
                        GpuTexture.USAGE_TEXTURE_BINDING | GpuTexture.USAGE_COPY_SRC, format, 2, 1, 1, 1);
                    images.add(image);
                    var view = device.createTextureView(image);
                    views.add(view);
                    if (format.hasDepthAspect())
                        descriptor.withAttachment(view, 0f);
                    else
                        descriptor.withAttachment(view, clear.get(index));
                }
                var encoder = device.createCommandEncoder();
                try (var pass = encoder.createRenderPass(descriptor.build())) {
                    while (pass.activeSubpass() != RenderPassLayouts.OIT_COMPOSITE_SUBPASS)
                        pass.nextSubpass();
                    pass.setPipeline(compiled);
                    pass.setUniform("DepthBoundsSampler", views.get(3));
                    pass.setUniform("AccumulateSampler", views.get(6));
                    pass.setUniform("Bins0", views.get(4));
                    pass.setUniform("Bins1", views.get(5));
                    pass.draw(3, 1, 0, 0);
                }
                encoder.copyTextureToBuffer(images.getFirst(), read, 0, 0);
                try (var fence = encoder.createFence()) {
                    encoder.submit();
                    assertTrue(fence.awaitCompletion(-1));
                }
                try (var mapped = read.slice().map(true, false)) {
                    for (int pixel = 0; pixel < 2; ++pixel) {
                        int value = mapped.data().getInt(pixel * 4);
                        assertEquals(128, value & 255, 1);
                        assertEquals(0, value & 0x00ffff00);
                    }
                }
            } finally {
                views.reversed().forEach(GpuTextureView::close);
                images.reversed().forEach(GpuTexture::close);
            }
        }
    }
}
