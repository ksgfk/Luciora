package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.pipeline.CompareOp;
import com.mojang.renderpearl.api.pipeline.DepthStencilState;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.client.pipeline.WorldFrameGraph;
import dev.luciora.client.pipeline.WorldOitCollector;
import dev.luciora.client.pipeline.WorldRenderQueue;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.nio.ByteOrder;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Map;
import net.minecraft.resources.Identifier;
import org.joml.Matrix4f;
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

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void viewModelClearsWorldDepthAcrossAdjacentAndObservedBoundaries(NativeEnvironment.Backend api) throws Exception {
        var id = Identifier.parse("fixture:hand");
        var marker = RenderPipeline.builder().withLocation(id).withVertexShader(id).withFragmentShader(id)
            .withCull(false).withPrimitiveTopology(PrimitiveTopology.TRIANGLES).withColorTargetState(ColorTargetState.DEFAULT)
            .withDepthStencilState(new DepthStencilState(CompareOp.GREATER_THAN, true)).build();
        var shaders = Map.of(Identifier.parse("fixture:shaders/hand.vsh"), """
            #version 450
            void main() {
                vec2 v = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
                gl_Position = vec4(v * 2.0 - 1.0, 0.625, 1.0);
            }
            """, Identifier.parse("fixture:shaders/hand.fsh"), """
            #version 450
            layout(location=0) out vec4 color;
            void main(){color=vec4(1,0,0,1);}
            """);
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var source = new NativeRenderPearlTest.Sources(shaders);
             var program = TestPipelines.compile(device, marker, source, Runnable::run).join().finishCompile();
             var color = device.createTexture("main", USAGE, GpuFormat.RGBA8_UNORM, 2, 1, 1, 1);
             var depth = device.createTexture("MainDepth", USAGE, GpuFormat.D32_FLOAT, 2, 1, 1, 1);
             var mainView = device.createTextureView(color); var depthView = device.createTextureView(depth);
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 3072)) {
            var encoder = device.createCommandEncoder();
            var main = new TestRenderTarget(() -> "world").withColorAttachment(mainView).withDepthAttachment(depthView).build();
            for (int i = 0; i < 2; ++i) {
                encoder.clearColorAndDepthTextures(color, new Vector4f(0, 1, 0, 1), depth, .95);
                device.recordWorldNode(main, null, WorldOitCollector.view(new Matrix4f(), 0), WorldFrameGraph.MAIN, () -> {});
                if (i == 1)
                    encoder.copyTextureToBuffer(depth, read, 2048, 0);
                encoder.clearDepthTexture(depth, 0);
                var projection = new Matrix4f().perspective(1.2f, 2, .05f, 100);
                try (var pass = ScopedValue.where(LucioraGpuDevice.VIEW_MODEL_PROJECTION, projection).call(() -> encoder.createRenderPass(main))) {
                    // The vanilla feature dispatcher marks its sub-queues inside the hand pass.
                    LucioraGpuDevice.markWorldQueue(pass, i == 0 ? 210 : 300);
                    pass.setPipeline(program);
                    pass.enableScissor(1, 0, 1, 1);
                    pass.draw(3, 1, 0, 0);
                }
                encoder.copyTextureToBuffer(color, read, i * 1024, 0);
                encoder.copyTextureToBuffer(depth, read, i * 1024 + 512, 0);
            }
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            try (var mapped = read.slice().map(true, false)) {
                var data = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                for (int i = 0; i < 2; ++i) {
                    assertEquals(0xff00ff00, data.getInt(i * 1024));
                    assertEquals(0xff0000ff, data.getInt(i * 1024 + 4));
                    assertEquals(0f, data.getFloat(i * 1024 + 512));
                    assertEquals(.625f, data.getFloat(i * 1024 + 516), .00001f);
                }
                assertEquals(.95f, data.getFloat(2048), .00001f);
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void independentGizmoDepthOnlyIntegratesCoveredPixels(NativeEnvironment.Backend api) throws Exception {
        var id = Identifier.parse("fixture:gizmo");
        var marker = RenderPipeline.builder().withLocation(id).withVertexShader(id).withFragmentShader(id)
            .withCull(false).withPrimitiveTopology(PrimitiveTopology.TRIANGLES).withColorTargetState(ColorTargetState.DEFAULT)
            .withDepthStencilState(new DepthStencilState(CompareOp.GREATER_THAN, true)).build();
        var shaders = Map.of(Identifier.parse("fixture:shaders/gizmo.vsh"), """
            #version 450
            void main() {
                vec2 v = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
                gl_Position = vec4(v * 2.0 - 1.0, 0.625, 1.0);
            }
            """, Identifier.parse("fixture:shaders/gizmo.fsh"), """
            #version 450
            layout(location=0) out vec4 color;
            void main(){color=vec4(1,0,0,1);}
            """);
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var source = new NativeRenderPearlTest.Sources(shaders);
             var program = TestPipelines.compile(device, marker, source, Runnable::run).join().finishCompile();
             var color = device.createTexture("main", USAGE, GpuFormat.RGBA8_UNORM, 2, 1, 1, 1);
             var depth = device.createTexture("MainDepth", USAGE, GpuFormat.D32_FLOAT, 2, 1, 1, 1);
             var outline = device.createTexture("outline", USAGE, GpuFormat.RGBA8_UNORM, 2, 1, 1, 1);
             var mainView = device.createTextureView(color); var depthView = device.createTextureView(depth);
             var outlineView = device.createTextureView(outline);
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 3072)) {
            var encoder = device.createCommandEncoder();
            var main = new TestRenderTarget(() -> "world").withColorAttachment(mainView).withDepthAttachment(depthView).build();
            for (int i = 0; i < 2; ++i) {
                encoder.clearColorAndDepthTextures(color, new Vector4f(0, 1, 0, 1), depth, .875);
                encoder.clearColorTexture(outline, new Vector4f(1));
                var view = WorldOitCollector.view(new Matrix4f(), 8 | i * 16);
                device.recordWorldNode(main, outlineView, view, WorldFrameGraph.MAIN, () -> {
                    try (var pass = device.openWorldStage(main)) {
                        WorldRenderQueue.ALWAYS_ON_TOP.mark(pass);
                        pass.setPipeline(program);
                        pass.enableScissor(1, 0, 1, 1);
                        pass.draw(3, 1, 0, 0);
                    }
                });
                encoder.copyTextureToBuffer(color, read, 1536 * i, 0);
                encoder.copyTextureToBuffer(depth, read, 1536 * i + 512, 0);
                encoder.copyTextureToBuffer(outline, read, 1536 * i + 1024, 0);
            }
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            try (var mapped = read.slice().map(true, false)) {
                var data = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                for (int i = 0; i < 2; ++i) {
                    int base = 1536 * i;
                    assertEquals(0xff00ff00, data.getInt(base));
                    assertEquals(0xff0000ff, data.getInt(base + 4));
                    assertEquals(.875f, data.getFloat(base + 512));
                    assertEquals(i == 0 ? .875f : .625f, data.getFloat(base + 516));
                    assertEquals(0L, data.getLong(base + 1024), "external outline cleared independently");
                }
            }
        }
    }
}
