package dev.luciora.worldprobe;

import static dev.luciora.worldprobe.WorldIntegrationProbe.require;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.pipeline.RenderTarget;
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.pipeline.CompareOp;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.pipeline.DepthStencilState;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import dev.luciora.bridge.TestPipelines;
import dev.luciora.client.pipeline.WorldRenderQueue;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import net.minecraft.resources.Identifier;

final class CustomOverlayProbe implements AutoCloseable {
    private final LucioraGpuDevice device;
    private final CompiledRenderPipeline pipeline;
    private final ByteBuffer depth = ByteBuffer.allocateDirect(4).order(ByteOrder.nativeOrder());

    CustomOverlayProbe(LucioraGpuDevice device) {
        this.device = device;
        var id = Identifier.parse("luciora-world-probe:marker");
        var marker = RenderPipeline.builder().withLocation(id).withVertexShader(id).withFragmentShader(id).withCull(false).withPrimitiveTopology(PrimitiveTopology.TRIANGLES).withColorTargetState(ColorTargetState.DEFAULT).withDepthStencilState(new DepthStencilState(CompareOp.GREATER_THAN, false)).withPushConstantSize(4).build();
        try (ShaderSource source = new ShaderSource() {
            @Override
            public String getShader(Identifier shader, ShaderType type) {
                return type == ShaderType.VERTEX ? """
                    #version 450
                    layout(push_constant) uniform Push { float depth; } pc;
                    void main() {
                        vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
                        gl_Position = vec4(p * 2.0 - 1.0, pc.depth, 1.0);
                    }
                    """ : """
                    #version 450
                    layout(location = 0) out vec4 color;
                    void main() { color = vec4(0, 1, 0, 1); }
                    """;
            }

            @Override
            public CachedIncludeSource getInclude(Identifier id) {
                return null;
            }

            @Override
            public void close() {}
        }) {
            pipeline = TestPipelines.compile(device, marker, source, Runnable::run).join().finishCompile();
        }
    }

    void draw() {
        try (var pass = device.openWorldStage()) {
            WorldRenderQueue.SOLID_FEATURES.mark(pass);
            pass.setPipeline(pipeline);
            pass.enableScissor(0, 0, 1, 1);
            pass.pushConstants(depth.putFloat(0, 0.5f));
            pass.draw(3, 1, 0, 0);
            pass.enableScissor(1, 0, 1, 1);
            pass.pushConstants(depth.putFloat(0, 1.0f));
            pass.draw(3, 1, 0, 0);
        }
    }

    void verify(RenderTarget target) {
        verifyPixels(device, target, 0xffff00ff, 0xff00ff00, "depth hides the first CUSTOM draw and permits the second");
    }

    static void verifyPixels(LucioraGpuDevice device, RenderTarget target, int first, int second, String description) {
        var encoder = device.createCommandEncoder();
        try (var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 512)) {
            encoder.copyTextureToBuffer(target.getColorTexture(), read, 0, 0, 0, 0, 2, 1);
            try (var fence = encoder.createFence()) {
                encoder.submit();
                require(fence.awaitCompletion(-1), "overlay readback completed");
            }
            try (var mapped = read.slice().map(true, false)) {
                var pixels = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                require(pixels.getInt(0) == first && pixels.getInt(4) == second, description);
            }
        }
    }

    @Override
    public void close() {
        pipeline.close();
    }
}
