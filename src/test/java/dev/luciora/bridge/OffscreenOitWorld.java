package dev.luciora.bridge;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.UniformType;
import dev.luciora.client.pipeline.WorldFrameGraph;
import dev.luciora.client.pipeline.WorldOitCollector;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.util.ArrayList;
import java.util.Map;
import java.util.function.BiConsumer;
import net.minecraft.client.renderer.oit.OitStage;
import net.minecraft.resources.Identifier;
import org.joml.Matrix4f;

final class OffscreenOitWorld {
    private OffscreenOitWorld() {}

    /** Surround one material stage with deterministic geometry and observe it through the real compositor. */
    static final class Controls implements AutoCloseable {
        private final ArrayList<CompiledRenderPipeline> programs = new ArrayList<>();

        Controls(LucioraGpuDevice device) {
            var id = Identifier.parse("fixture:oit_controls");
            try (var source = new NativeRenderPearlTest.Sources(Map.of(
                Identifier.parse("fixture:shaders/oit_controls.vsh"), """
                    #version 450
                    void main() {
                        vec2 v = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
                        gl_Position = vec4(v * 2.0 - 1.0, 0.5, 1.0);
                    }
                    """, Identifier.parse("fixture:shaders/oit_controls.fsh"), """
                    #version 450
                    layout(location=0) out vec4 color;
                    #if defined(OIT_DEPTH_BOUNDS)
                    void main(){color = vec4(-0.125, 0.5, 0, 0);}
                    #elif defined(OIT_TRANSMITTANCE)
                    layout(input_attachment_index=0) uniform subpassInput DepthBoundsSampler;
                    layout(location=1) out vec4 second;
                    void main() {
                        vec4 b = subpassLoad(DepthBoundsSampler);
                        if (b.x < -1e30) discard;
                        color = b;
                        second = vec4(0.25, 0.25, 0.25, 0.69314718);
                    }
                    #else
                    layout(input_attachment_index=0) uniform subpassInput DepthBoundsSampler;
                    layout(input_attachment_index=2) uniform subpassInput Bins0;
                    layout(input_attachment_index=3) uniform subpassInput Bins1;
                    void main() {
                        vec4 b = subpassLoad(DepthBoundsSampler);
                        vec4 low = subpassLoad(Bins0), high = subpassLoad(Bins1);
                        if (b.x < -1e30 || all(equal(high, vec4(0))) && all(equal(low, vec4(0)))) discard;
                        color = vec4(0.5 + 0.2*(low.rgb + high.rgb) + 0.1*b.rgb, 1);
                    }
                    #endif
                    """))) {
                for (var stage : OitStage.values()) {
                    var builder = RenderPipeline.builder().withLocation(id).withVertexShader(id).withFragmentShader(id)
                        .withShaderDefine("OIT_" + stage.name()).withCull(false)
                        .withPrimitiveTopology(PrimitiveTopology.TRIANGLES).withColorTargetState(ColorTargetState.DEFAULT);
                    if (stage != OitStage.DEPTH_BOUNDS) {
                        var inputs = BindGroupLayout.builder().withUniform("DepthBoundsSampler", UniformType.INPUT_ATTACHMENT);
                        if (stage == OitStage.ACCUMULATE)
                            inputs.withUniform("Bins0", UniformType.INPUT_ATTACHMENT).withUniform("Bins1", UniformType.INPUT_ATTACHMENT);
                        builder.withBindGroupLayout(inputs.build());
                    }
                    if (stage == OitStage.TRANSMITTANCE)
                        builder.withColorTargetState(1, ColorTargetState.DEFAULT);
                    programs.add(TestPipelines.compile(device, builder.build(), source, Runnable::run).join().finishCompile());
                }
            }
        }

        void draw(OitStage stage, RenderPass pass) {
            pass.setPipeline(programs.get(stage.ordinal()));
            pass.draw(3, 1, 0, 0);
        }

        @Override
        public void close() {
            programs.forEach(CompiledRenderPipeline::close);
        }
    }

    static void record(LucioraGpuDevice device, RenderPassDescriptor main, BiConsumer<OitStage, RenderPass> geometry) {
        device.recordWorldNode(main, null, WorldOitCollector.view(new Matrix4f().translation(0, 0, .25f), 2 | 4),
            WorldFrameGraph.CLEAR | WorldFrameGraph.MAIN, () -> WorldOitCollector.record(device, main, ignored -> {}, geometry));
    }
}
